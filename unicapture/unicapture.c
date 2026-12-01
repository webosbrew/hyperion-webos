#include "unicapture.h"
#include "converter.h"
#include "log.h"
#include "utils.h"
#include <dlfcn.h>
#include <libyuv.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DLSYM_ERROR_CHECK()                         \
    if ((error = dlerror()) != NULL) {              \
        ERR("Error! dlsym failed, msg: %s", error); \
        return -2;                                  \
    }

static int reserve_buffer(uint8_t** buffer, size_t* capacity, size_t size)
{
    if (*capacity >= size) {
        return 0;
    }

    uint8_t* new_buffer = realloc(*buffer, size);
    if (!new_buffer) {
        return -1;
    }

    *buffer = new_buffer;
    *capacity = size;
    return 0;
}

static void borrow_frame(frame_info_t* output, const frame_info_t* input)
{
    *output = *input;
}

int unicapture_init_backend(cap_backend_config_t* config, capture_backend_t* backend, const char* name)
{
    char* error;
    void* handle = dlopen(name, RTLD_LAZY);

    DBG("%s: loading...", name);

    if (handle == NULL) {
        WARN("Unable to load %s: %s", name, dlerror());
        return -1;
    }

    dlerror();

    *(void**)(&backend->init) = dlsym(handle, "capture_init");
    DLSYM_ERROR_CHECK();
    *(void**)(&backend->cleanup) = dlsym(handle, "capture_cleanup");
    DLSYM_ERROR_CHECK();

    *(void**)(&backend->start) = dlsym(handle, "capture_start");
    DLSYM_ERROR_CHECK();
    *(void**)(&backend->terminate) = dlsym(handle, "capture_terminate");
    DLSYM_ERROR_CHECK();

    *(void**)(&backend->acquire_frame) = dlsym(handle, "capture_acquire_frame");
    DLSYM_ERROR_CHECK();
    *(void**)(&backend->release_frame) = dlsym(handle, "capture_release_frame");
    DLSYM_ERROR_CHECK();

    *(void**)(&backend->wait) = dlsym(handle, "capture_wait");
    DLSYM_ERROR_CHECK();

    DBG("%s: loaded, initializing...", name);

    int ret = backend->init(config, &backend->state);

    if (ret == 0) {
        backend->name = strdup(name);
        DBG("%s: success", name);
    } else {
        ERR("%s: init failure, code: %d", name, ret);
    }

    return ret;
}

int unicapture_try_backends(cap_backend_config_t* config, capture_backend_t* backend, const char* const* candidates)
{
    int ret = 0;
    for (int i = 0; candidates[i] != NULL; i++) {
        ret = unicapture_init_backend(config, backend, candidates[i]);
        if (ret == 0) {
            DBG("try_backends: %s succeeded", candidates[i]);
            return 0;
        } else {
            WARN("try_backends: backend: %s failed with code: %d", candidates[i], ret);
        }
    }

    ERR("Try backends failed!");
    return -1;
}

void* unicapture_vsync_handler(void* data)
{
    unicapture_state_t* this = (unicapture_state_t*)data;

    INFO("vsync thread starting...");

    while (this->vsync_thread_running) {
        if (this->vsync && this->fallback_video_running && this->fallback_video_capture && this->fallback_video_capture->wait) {
            if ((this->fallback_video_capture->wait(this->fallback_video_capture->state)) == -99) {
                INFO("Stopping Histogram fallback capture for restart.");
                this->fallback_video_capture->terminate(this->fallback_video_capture->state);
                this->fallback_video_running = false;
            }
        } else if (this->vsync) {
            pthread_mutex_lock(&this->video_lock);
            if (this->video_capture_running && this->video_capture != NULL && this->video_capture->state != NULL && this->video_capture->wait) {
                this->vsync_in_video_wait = true;
                int vw_rc = this->video_capture->wait(this->video_capture->state);
                this->vsync_in_video_wait = false;
                bool is_vtcapture = (this->video_capture->name && strstr(this->video_capture->name, "vtcapture") != NULL);
                if (vw_rc == -99) {
                    INFO("Stopping video capture.");
                    if (is_vtcapture && ++this->vtcapture_stall_count >= 1 && this->fallback_video_capture != NULL) {
                        WARN("Primary video capture stalled (%u times), enabling Histogram fallback...", this->vtcapture_stall_count);
                        this->vtcapture_stalled = true;
                    } else {
                        this->video_capture->terminate(this->video_capture->state);
                        this->video_capture_running = false;
                    }
                } else if (is_vtcapture && (vw_rc == -17 || vw_rc == -13) && this->fallback_video_capture != NULL) {
                    if (++this->vtcapture_stall_count >= 3) {
                        WARN("Primary video capture DRM-blocked in wait (rc=%d, %u times), enabling Histogram fallback...", vw_rc, this->vtcapture_stall_count);
                        this->vtcapture_stalled = true;
                    }
                } else if (vw_rc == 0) {
                    this->vtcapture_stall_count = 0;
                }
                pthread_mutex_unlock(&this->video_lock);
            } else {
                pthread_mutex_unlock(&this->video_lock);
                usleep(1000000 / (this->fps == 0 ? 30 : this->fps));
            }
        } else {
            usleep(1000000 / (this->fps == 0 ? 30 : this->fps));
        }
        pthread_mutex_lock(&this->vsync_lock);
        pthread_cond_signal(&this->vsync_cond);
        pthread_mutex_unlock(&this->vsync_lock);
    }

    INFO("vsync thread finished");

    return NULL;
}

void* unicapture_run(void* data)
{
    unicapture_state_t* this = (unicapture_state_t*)data;
    capture_backend_t* ui_capture = this->ui_capture;
    capture_backend_t* video_capture = this->video_capture;
    capture_backend_t* fallback_video_capture = this->fallback_video_capture;

    uint64_t framecounter = 0;
    uint64_t framecounter_start = getticks_us();

    uint64_t last_video_start = 0;
    uint64_t last_fallback_start = 0;
    uint64_t last_primary_probe = 0;
    unsigned home_probe_hits = 0;
    unsigned video_acquire_failures = 0;
    bool drm_fallback_active = false;
    uint64_t last_ui_start = 0;

    converter_t ui_converter;
    converter_t video_converter;
    converter_t final_converter;

    converter_init(&ui_converter);
    converter_init(&video_converter);
    converter_init(&final_converter);

    pthread_mutex_init(&this->vsync_lock, NULL);
    pthread_mutex_init(&this->video_lock, NULL);
    pthread_cond_init(&this->vsync_cond, NULL);

    frame_info_t blended_frame = { PIXFMT_INVALID };
    frame_info_t final_frame = { PIXFMT_INVALID };
    size_t blended_frame_capacities[MAX_PLANES] = { 0 };
    uint8_t* blend_alpha_y = NULL;
    size_t blend_alpha_y_capacity = 0;

    this->vsync_thread_running = true;
    pthread_create(&this->vsync_thread, NULL, unicapture_vsync_handler, this);

    while (this->running) {
        uint64_t now = getticks_us();

        if ((now - last_ui_start) > 1000000 && ui_capture != NULL && !this->ui_capture_running) {
            last_ui_start = now;
            DBG("Attempting UI capture init...");
            if (ui_capture->start(ui_capture->state) == 0) {
                INFO("UI capture started");
                this->ui_capture_running = true;
            }
        }

        if (drm_fallback_active && fallback_video_capture != NULL && !this->fallback_video_running && (last_fallback_start == 0 || (now - last_fallback_start) > 500000)) {
            last_fallback_start = now;
            if (fallback_video_capture->start(fallback_video_capture->state) == 0) {
                INFO("Histogram DRM fallback started");
                this->histogram_used_in_session = true;
                this->app_switched = false;
                this->drm_fallback_start_us = now;
                this->fallback_video_running = true;
                if (this->fallback_callback != NULL) {
                    this->fallback_callback(this->callback_data, true);
                }
                if (this->fallback_callback != NULL)
                    this->fallback_callback(this->callback_data, true);
                last_primary_probe = now;
                home_probe_hits = 0;
            } else {
                DBG("Histogram DRM fallback waiting for DRM pipeline to settle, will retry...");
            }
        }
        if (!drm_fallback_active && this->vtcapture_stalled && fallback_video_capture != NULL && !this->fallback_video_running) {
            INFO("Starting Histogram fallback immediately after primary video stall...");
            pthread_mutex_lock(&this->video_lock);
            if (this->video_capture_running && video_capture != NULL && video_capture->state != NULL) {
                video_capture->terminate(video_capture->state);
                this->video_capture_running = false;
            }
            if (video_capture != NULL && video_capture->cleanup && video_capture->state != NULL) {
                video_capture->cleanup(video_capture->state);
                video_capture->state = NULL;
            }
            pthread_mutex_unlock(&this->video_lock);
            this->app_switched = false;
            drm_fallback_active = true;
            last_primary_probe = now;
            last_fallback_start = 0;
        }
        if (!drm_fallback_active && !this->vtcapture_stalled && (now - last_video_start) > 3000000 && video_capture != NULL && !this->video_capture_running) {
            last_video_start = now;
            DBG("Attempting video capture init...");
            if (video_capture->state == NULL && video_capture->init) {
                if (video_capture->init(&this->video_config, &video_capture->state) != 0) {
                    video_capture->state = NULL;
                }
            }
            int start_rc = (video_capture->state != NULL) ? video_capture->start(video_capture->state) : -1;
            if (start_rc == 0) {
                INFO("Video capture started");
                this->video_capture_running = true;
            } else if (((!this->hdmi_app_foreground && !this->home_app_foreground && (start_rc == -13 || this->drm_app_foreground)) || this->vtcapture_stalled || (this->hdmi_app_foreground && this->histogram_used_in_session)) && fallback_video_capture != NULL && !this->fallback_video_running) {
                INFO("Starting Histogram fallback (rc=%d, drm_fg=%d, hdmi_fg=%d, stalled=%d)...", start_rc, this->drm_app_foreground, this->hdmi_app_foreground, this->vtcapture_stalled);
                if (video_capture->cleanup && video_capture->state != NULL) {
                    video_capture->cleanup(video_capture->state);
                    video_capture->state = NULL;
                }
                usleep(150000);
                this->app_switched = false;
                drm_fallback_active = true;
                last_primary_probe = now;
                last_fallback_start = 0;
            }
        }

        int ret = 0;
        uint64_t frame_start = getticks_us();

        pthread_mutex_lock(&this->vsync_lock);
        pthread_cond_wait(&this->vsync_cond, &this->vsync_lock);
        pthread_mutex_unlock(&this->vsync_lock);
        uint64_t frame_wait = getticks_us();

        frame_info_t ui_frame = { PIXFMT_INVALID };
        frame_info_t ui_frame_converted = { PIXFMT_INVALID };
        frame_info_t video_frame = { PIXFMT_INVALID };
        frame_info_t video_frame_converted = { PIXFMT_INVALID };

        // Capture frames
        bool histogram_primary = (this->video_capture_running && video_capture && video_capture->name && strcmp(video_capture->name, "libhistogram_backend.so") == 0);
        if (this->ui_capture_running && !this->fallback_video_running && !histogram_primary) {
            if ((ret = ui_capture->acquire_frame(ui_capture->state, &ui_frame)) != 0) {
                ui_frame.pixel_format = PIXFMT_INVALID;
            }
        }

        pthread_mutex_lock(&this->video_lock);
        if (this->video_capture_running && video_capture != NULL && video_capture->state != NULL) {
            if ((ret = video_capture->acquire_frame(video_capture->state, &video_frame)) != 0) {
                DBG("video_capture acquire_frame failed: %d", ret);
                video_frame.pixel_format = PIXFMT_INVALID;
                if (!this->hdmi_app_foreground && !this->home_app_foreground && (++video_acquire_failures >= 2 || this->vtcapture_stalled) && fallback_video_capture != NULL) {
                    INFO("DRM interruption detected (ret=%d, stalled=%d), releasing primary driver for Histogram fallback...", ret, this->vtcapture_stalled);
                    this->video_capture_running = false;
                    video_capture->terminate(video_capture->state);
                    if (video_capture->cleanup && video_capture->state != NULL) {
                        video_capture->cleanup(video_capture->state);
                        video_capture->state = NULL;
                    }
                    pthread_mutex_unlock(&this->video_lock);
                    usleep(200000);
                    video_acquire_failures = 0;
                    this->app_switched = false;
                    drm_fallback_active = true;
                    last_primary_probe = now;
                    last_fallback_start = 0;
                } else {
                    pthread_mutex_unlock(&this->video_lock);
                }
            } else {
                pthread_mutex_unlock(&this->video_lock);
                video_acquire_failures = 0;
                if (drm_fallback_active) {
                    INFO("Unprotected video recovered");
                    drm_fallback_active = false;
                }
            }
        } else {
            pthread_mutex_unlock(&this->video_lock);
        }

        if (drm_fallback_active && fallback_video_capture != NULL) {
            if (this->app_switched && !this->drm_app_foreground && !(this->hdmi_app_foreground && this->vtcapture_stalled)) {
                this->app_switched = false;
                INFO("Foreground app changed, exiting Histogram DRM fallback to restore UI/video capture");
                if (this->fallback_video_running) {
                    fallback_video_capture->terminate(fallback_video_capture->state);
                    this->fallback_video_running = false;
                    if (this->fallback_callback != NULL)
                        this->fallback_callback(this->callback_data, false);
                }
                drm_fallback_active = false;
                this->vtcapture_stalled = false;
                this->vtcapture_stall_count = 0;
                video_acquire_failures = 0;
            }
        }
        if (drm_fallback_active && fallback_video_capture != NULL) {
            if (this->fallback_video_running && (ret = fallback_video_capture->acquire_frame(fallback_video_capture->state, &video_frame)) != 0) {
                video_frame.pixel_format = PIXFMT_INVALID;
                if (ret == -1) {
                    fallback_video_capture->terminate(fallback_video_capture->state);
                    this->fallback_video_running = false;
                    if (!this->drm_app_foreground && !this->hdmi_app_foreground) {
                        INFO("Histogram DRM stream ended on non-DRM app, returning to normal UI/video capture");
                        drm_fallback_active = false;
                        this->vtcapture_stalled = false;
                        this->vtcapture_stall_count = 0;
                        video_acquire_failures = 0;
                        if (this->fallback_callback != NULL)
                            this->fallback_callback(this->callback_data, false);
                    } else {
                        INFO("Histogram worker exited while DRM/HDMI still active, scheduling immediate restart");
                        last_fallback_start = 0;
                    }
                    if (this->ui_capture_running && ui_capture != NULL && ui_capture->acquire_frame(ui_capture->state, &ui_frame) != 0) {
                        ui_frame.pixel_format = PIXFMT_INVALID;
                    }
                } else if (ret == -2 && this->ui_capture_running && ui_capture != NULL) {
                    if (ui_capture->acquire_frame(ui_capture->state, &ui_frame) != 0) {
                        ui_frame.pixel_format = PIXFMT_INVALID;
                    }
                }
            }
            if (false && (now - last_primary_probe) > 3000000 && video_capture != NULL) {
                last_primary_probe = now;
                if (video_capture->state == NULL && video_capture->init) {
                    if (video_capture->init(&this->video_config, &video_capture->state) != 0) {
                        video_capture->state = NULL;
                    }
                }
                int probe_rc = (video_capture->state != NULL) ? video_capture->start(video_capture->state) : -17;
                if (probe_rc == 0) {
                    home_probe_hits = 0;
                    INFO("Unprotected video active again, switching back from Histogram to primary video capture");
                    if (this->fallback_video_running) {
                        fallback_video_capture->terminate(fallback_video_capture->state);
                        this->fallback_video_running = false;
                    }
                    drm_fallback_active = false;
                    this->video_capture_running = true;
                    video_acquire_failures = 0;
                } else if (probe_rc != -17) {
                    if (video_capture->cleanup && video_capture->state != NULL) {
                        video_capture->cleanup(video_capture->state);
                        video_capture->state = NULL;
                    }
                    if (++home_probe_hits >= 2) {
                        home_probe_hits = 0;
                        INFO("DRM session ended (Home/UI active, rc=%d), returning to UI capture", probe_rc);
                        if (this->fallback_video_running) {
                            fallback_video_capture->terminate(fallback_video_capture->state);
                            this->fallback_video_running = false;
                        }
                        drm_fallback_active = false;
                        video_acquire_failures = 0;
                    }
                } else {
                    home_probe_hits = 0;
                    if (video_capture->cleanup && video_capture->state != NULL) {
                        video_capture->cleanup(video_capture->state);
                        video_capture->state = NULL;
                    }
                }
            }
            if (false) {
                last_primary_probe = now;
                if (this->fallback_video_running) {
                    fallback_video_capture->terminate(fallback_video_capture->state);
                    this->fallback_video_running = false;
                    usleep(150000);
                }
                if (video_capture->state == NULL && video_capture->init) {
                    if (video_capture->init(&this->video_config, &video_capture->state) != 0) {
                        video_capture->state = NULL;
                    }
                }
                if (video_capture->state != NULL && video_capture->start(video_capture->state) == 0) {
                    frame_info_t probe_frame = { 0 };
                    if (video_capture->acquire_frame(video_capture->state, &probe_frame) == 0 && probe_frame.pixel_format != PIXFMT_INVALID) {
                        if (video_capture->release_frame)
                            video_capture->release_frame(video_capture->state, &probe_frame);
                        INFO("Primary video capture confirmed active again, leaving Histogram DRM fallback");
                        this->video_capture_running = true;
                        video_acquire_failures = 0;
                        drm_fallback_active = false;
                    } else {
                        video_capture->terminate(video_capture->state);
                        if (video_capture->cleanup && video_capture->state) {
                            video_capture->cleanup(video_capture->state);
                            video_capture->state = NULL;
                        }
                        usleep(150000);
                        last_fallback_start = 0;
                    }
                } else {
                    last_fallback_start = 0;
                }
            }
        }

        uint64_t frame_acquired = getticks_us();
        pixel_format_t target_format = (video_frame.pixel_format == PIXFMT_RGB) ? PIXFMT_RGB : this->target_format;
        pixel_format_t blend_format = (target_format == PIXFMT_RGB || target_format == PIXFMT_ARGB) ? PIXFMT_ARGB : PIXFMT_YUV420_SEMI_PLANAR;

        // Convert frame to suitable video formats
        if (ui_frame.pixel_format != PIXFMT_INVALID) {
            if (ui_frame.pixel_format == blend_format) {
                borrow_frame(&ui_frame_converted, &ui_frame);
            } else {
                converter_run(&ui_converter, &ui_frame, &ui_frame_converted, blend_format);
            }
        }

        if (video_frame.pixel_format != PIXFMT_INVALID) {
            if (video_frame.pixel_format == blend_format) {
                borrow_frame(&video_frame_converted, &video_frame);
            } else {
                converter_run(&video_converter, &video_frame, &video_frame_converted, blend_format);
            }
        }

        uint64_t frame_converted = getticks_us();

        bool got_frame = true;

        // Blend frames and prepare for sending
        if (video_frame.pixel_format != PIXFMT_RGB && video_frame_converted.pixel_format != PIXFMT_INVALID && ui_frame_converted.pixel_format != PIXFMT_INVALID) {
            const int width = video_frame_converted.width;
            const int height = video_frame_converted.height;

            if (target_format == PIXFMT_RGB || target_format == PIXFMT_ARGB) {
                if (reserve_buffer(&blended_frame.planes[0].buffer, &blended_frame_capacities[0], width * height * 4) != 0) {
                    got_frame = false;
                    WARN("Unable to allocate ARGB blend buffer");
                } else {
                    blended_frame.planes[0].stride = width * 4;
                    blended_frame.pixel_format = PIXFMT_ARGB;
                    blended_frame.width = width;
                    blended_frame.height = height;

                    ARGBBlend(ui_frame_converted.planes[0].buffer,
                        ui_frame_converted.planes[0].stride,
                        video_frame_converted.planes[0].buffer,
                        video_frame_converted.planes[0].stride,
                        blended_frame.planes[0].buffer,
                        4 * width,
                        width,
                        height);
                }
            }

            if (got_frame && target_format == PIXFMT_YUV420_SEMI_PLANAR) {
                const int uv_height = height / 2;

                if (reserve_buffer(&blended_frame.planes[0].buffer, &blended_frame_capacities[0], width * height) != 0
                    || reserve_buffer(&blended_frame.planes[1].buffer, &blended_frame_capacities[1], width * height / 2) != 0
                    || reserve_buffer(&blend_alpha_y, &blend_alpha_y_capacity, width * height) != 0) {
                    got_frame = false;
                    WARN("Unable to allocate NV12 blend buffers");
                } else {
                    blended_frame.planes[0].stride = width;
                    blended_frame.planes[1].stride = width;
                    blended_frame.height = height;
                    blended_frame.width = width;
                    blended_frame.pixel_format = PIXFMT_YUV420_SEMI_PLANAR;

                    ARGBExtractAlpha(ui_frame.planes[0].buffer,
                        ui_frame.planes[0].stride,
                        blend_alpha_y,
                        width,
                        width,
                        height);

                    BlendPlane(ui_frame_converted.planes[0].buffer,
                        ui_frame_converted.planes[0].stride,
                        video_frame_converted.planes[0].buffer,
                        video_frame_converted.planes[0].stride,
                        blend_alpha_y,
                        width,
                        blended_frame.planes[0].buffer,
                        blended_frame.planes[0].stride,
                        width,
                        height);

                    BlendPlane(ui_frame_converted.planes[1].buffer,
                        ui_frame_converted.planes[1].stride,
                        video_frame_converted.planes[1].buffer,
                        video_frame_converted.planes[1].stride,
                        blend_alpha_y,
                        width * 2,
                        blended_frame.planes[1].buffer,
                        blended_frame.planes[1].stride,
                        width,
                        uv_height);
                }
            }
            if (got_frame) {
                if (blended_frame.pixel_format == target_format) {
                    final_frame = blended_frame;
                } else {
                    converter_run(&final_converter, &blended_frame, &final_frame, target_format);
                }
            }
        } else if (video_frame.pixel_format != PIXFMT_RGB && ui_frame_converted.pixel_format != PIXFMT_INVALID) {
            if (ui_frame_converted.pixel_format == target_format) {
                borrow_frame(&final_frame, &ui_frame_converted);
            } else {
                converter_run(&final_converter, &ui_frame_converted, &final_frame, target_format);
            }
        } else if (video_frame_converted.pixel_format != PIXFMT_INVALID) {
            if (video_frame_converted.pixel_format == target_format) {
                borrow_frame(&final_frame, &video_frame_converted);
            } else {
                converter_run(&final_converter, &video_frame_converted, &final_frame, target_format);
            }
        } else {
            got_frame = false;
            WARN("No valid frame to send...");
        }

        uint64_t frame_processed = getticks_us();

        if (this->dump_frames && got_frame && framecounter % 30 == 0) {
            char filename[256];
            snprintf(filename, sizeof(filename), "/tmp/hyperion-webos-dump.%03d.data", (int)(framecounter / 30) % 10);
            FILE* fd = fopen(filename, "wb");
            if (target_format == PIXFMT_RGB)
                fwrite(final_frame.planes[0].buffer, 3 * final_frame.width * final_frame.height, 1, fd);
            if (target_format == PIXFMT_ARGB)
                fwrite(final_frame.planes[0].buffer, 4 * final_frame.width * final_frame.height, 1, fd);
            if (target_format == PIXFMT_YUV420_SEMI_PLANAR) {
                fwrite(final_frame.planes[0].buffer, final_frame.width * final_frame.height, 1, fd);
                fwrite(final_frame.planes[1].buffer, final_frame.width * final_frame.height / 2, 1, fd);
            }
            fclose(fd);
            INFO("Buffer dumped to: %s", filename);
        }

        if (this->callback != NULL && (target_format == PIXFMT_RGB || target_format == PIXFMT_ARGB)) {
            static uint64_t last_hist_log = 0;
            if (video_frame.pixel_format == PIXFMT_RGB && final_frame.planes[0].buffer != NULL && (now - last_hist_log) >= 5000000ULL) {
                const uint8_t* p = final_frame.planes[0].buffer;
                size_t mid = ((size_t)(final_frame.height / 2) * (size_t)final_frame.width + (size_t)(final_frame.width / 2)) * 3;
                INFO("unicapture: sending DRM histogram frame to receiver (%dx%d, fmt=%d, px0=[%u,%u,%u], center=[%u,%u,%u])",
                    final_frame.width, final_frame.height, final_frame.pixel_format,
                    (unsigned)p[0], (unsigned)p[1], (unsigned)p[2],
                    (unsigned)p[mid], (unsigned)p[mid + 1], (unsigned)p[mid + 2]);
                last_hist_log = now;
            }
            this->callback(this->callback_data, final_frame.width, final_frame.height, final_frame.planes[0].buffer);
        }

        if (this->callback_nv12 != NULL && target_format == PIXFMT_YUV420_SEMI_PLANAR) {
            this->callback_nv12(this->callback_data, final_frame.width, final_frame.height, final_frame.planes[0].buffer,
                final_frame.planes[1].buffer, final_frame.planes[0].stride, final_frame.planes[1].stride);
        }

        uint64_t frame_sent = getticks_us();

        if (ui_frame.pixel_format != PIXFMT_INVALID) {
            ui_capture->release_frame(ui_capture->state, &ui_frame);
        }

        if (video_frame.pixel_format != PIXFMT_INVALID) {
            if (this->fallback_video_running && fallback_video_capture != NULL) {
                fallback_video_capture->release_frame(fallback_video_capture->state, &video_frame);
            } else {
                pthread_mutex_lock(&this->video_lock);
                if (this->video_capture_running && video_capture != NULL && video_capture->state != NULL) {
                    video_capture->release_frame(video_capture->state, &video_frame);
                }
                pthread_mutex_unlock(&this->video_lock);
            }
        }

        uint64_t frame_released = getticks_us();

        if (got_frame) {
            framecounter += 1;

            if (framecounter % 60 == 0) {
                double fps = (60 * 1000000.0) / (getticks_us() - framecounter_start);
                this->metrics.framerate = fps;
                DBG("Framerate: %.6f FPS; timings - wait: %lldus, acquire: %lldus, convert: %lldus, process; %lldus, send: %lldus, release: %lldus",
                    fps, frame_wait - frame_start, frame_acquired - frame_wait, frame_converted - frame_acquired, frame_processed - frame_converted, frame_sent - frame_processed, frame_released - frame_sent);

                DBG("        UI: pixfmt: %d; %dx%d", ui_frame.pixel_format, ui_frame.width, ui_frame.height);
                DBG("     VIDEO: pixfmt: %d; %dx%d", video_frame.pixel_format, video_frame.width, video_frame.height);
                DBG("CONV    UI: pixfmt: %d; %dx%d", ui_frame_converted.pixel_format, ui_frame_converted.width, ui_frame_converted.height);
                DBG("CONV VIDEO: pixfmt: %d; %dx%d", video_frame_converted.pixel_format, video_frame_converted.width, video_frame_converted.height);

                framecounter_start = getticks_us();
            }
        }
    }

    INFO("Shutting down...");

    if (this->vsync_thread_running) {
        DBG("Waiting for vsync thread to finish...");
        this->vsync_thread_running = false;
        pthread_join(this->vsync_thread, NULL);
    }

    if (this->ui_capture_running) {
        DBG("Terminating UI capture...");
        ui_capture->terminate(ui_capture->state);
        this->ui_capture_running = false;
    }

    pthread_mutex_lock(&this->video_lock);
    if (this->video_capture_running && video_capture != NULL && video_capture->state != NULL) {
        DBG("Terminating Video capture...");
        video_capture->terminate(video_capture->state);
        this->video_capture_running = false;
    }
    pthread_mutex_unlock(&this->video_lock);
    pthread_mutex_destroy(&this->video_lock);

    if (this->fallback_video_running && fallback_video_capture != NULL) {
        DBG("Terminating Histogram fallback capture...");
        fallback_video_capture->terminate(fallback_video_capture->state);
        this->fallback_video_running = false;
    }

    for (int i = 0; i < MAX_PLANES; i++) {
        if (blended_frame.planes[i].buffer != NULL) {
            free(blended_frame.planes[i].buffer);
            blended_frame.planes[i].buffer = NULL;
            blended_frame_capacities[i] = 0;
        }
    }
    free(blend_alpha_y);

    converter_release(&ui_converter);
    converter_release(&video_converter);
    converter_release(&final_converter);
    DBG("Done!");

    return NULL;
}

void unicapture_init(unicapture_state_t* this)
{
    memset(this, 0, sizeof(unicapture_state_t));
    this->vsync = true;
}

int unicapture_start(unicapture_state_t* this)
{
    if (this->running) {
        return 1;
    }

    this->running = true;
    pthread_create(&this->main_thread, NULL, unicapture_run, this);

    return 0;
}

int unicapture_stop(unicapture_state_t* this)
{
    if (!this->running) {
        return 1;
    }

    this->running = false;
    pthread_join(this->main_thread, NULL);

    return 0;
}
