/* The REST worker alone obtains tokens and copies the selected endpoint.
 * Only the stream task touches its socket. Page changes invalidate delivery
 * under the same lock that protects cam.jpeg. */
typedef struct {
    char url[BAMBUDDY_URL_MAX], key[BAMBUDDY_KEY_MAX], path[96 + TOKEN_MAX];
    uint32_t generation;
    unsigned frames;
    TickType_t last;
} stream_job_t;

static bool stream_current_locked(const stream_job_t *job)
{
    return job->generation == cam.generation && cam.interval_ms &&
           xTaskGetTickCount()-cam.lease < pdMS_TO_TICKS(CAMERA_LEASE_MS);
}
static bool stream_cancel(void *ctx)
{
    locked();
    bool stop = !stream_current_locked(ctx);
    unlocked();
    return stop;
}
static void stream_publish(void *ctx,uint8_t **jpeg,size_t *capacity,size_t len)
{
    stream_job_t *job = ctx;
    TickType_t now = xTaskGetTickCount();
    locked();
    if (!stream_current_locked(job)) {
        unlocked();
        return;
    }
    /* Hand over the completed frame and reclaim the previous slot. */
    uint8_t *old = cam.jpeg;
    size_t old_capacity = cam.capacity;
    cam.jpeg = *jpeg;
    cam.capacity = *capacity;
    *jpeg = old;
    *capacity = old_capacity;
    cam.len = len;
    cam.seq++;
    cam.state = BAMBUDDY_CAM_LIVE;
    cam.message[0] = 0;
    cam.failures = 0;
    cam_frame_at = now;
    unlocked();
    /* Reuse a consumed buffer or discard a stale pending frame. Never wait
     * with the lock held or reuse data belonging to a different session. */
    while (!*jpeg) {
        locked();
        if (!stream_current_locked(job)) {
            unlocked();
            return;
        }
        if (!cam.len || xTaskGetTickCount()-now >= pdMS_TO_TICKS(250)) {
            *jpeg = cam.jpeg;
            *capacity = cam.capacity;
            cam.jpeg = NULL;
            cam.capacity = cam.len = 0;
            unlocked();
            break;
        }
        unlocked();
        vTaskDelay(1);
    }
    unsigned ms = (now-job->last)*portTICK_PERIOD_MS;
    job->last = now;
    job->frames++;
    if (job->frames==1 || job->frames%40==0 || ms>1500)
        printf("[mjpeg] frames=%u gap_ms=%u bytes=%u free=%u\n",job->frames,ms,
               (unsigned)len,(unsigned)xPortGetFreeHeapSize());
}
static void stream_worker(void *arg)
{
    stream_job_t *job = arg;
    job->last = xTaskGetTickCount();
    int rc = bambu_mjpeg(job->url,job->path,job->key,BAMBUDDY_CAMERA_MAX,
                          stream_cancel,job,stream_publish);
    locked();
    bool expected = !stream_current_locked(job);
    if (!expected) {
        cam.failures = job->frames ? 0 : cam.failures + 1;
        if (rc == -404 || rc == -405) cam.failures = 2;
        if (rc == -401 || rc == -403) cam.renew = true;
        cam.state = BAMBUDDY_CAM_LOADING;
        snprintf(cam.message,sizeof(cam.message),"相机重连中…");
        free(cam.jpeg);
        cam.jpeg = NULL;
        cam.capacity = cam.len = 0;
    }
    cam.running = false;
    unlocked();
    printf("[mjpeg] stopped frames=%u cancelled=%d rc=%d\n",job->frames,expected,rc);
    wipe(job,sizeof(*job));
    free(job);
    vTaskDelete(NULL);
}

/* Called only from the REST worker. Discard an obsolete token result if the
 * page closed during the request. Two failed starts use snapshots this visit. */
static bool stream_start(uint32_t generation,int target)
{
    char why[64]="";
    int token = camera_token(why,sizeof(why));
    if (token < 0) {
        locked();
        if (cam.generation == generation) {
            cam.failures++;
            cam.state = BAMBUDDY_CAM_ERROR;
            snprintf(cam.message,sizeof(cam.message),"%s",why);
        }
        unlocked();
        return true;
    }
    bambu_http_drop_idle();
    stream_job_t *job = calloc(1,sizeof(*job));
    if (!job) return false;
    job->generation = generation;
    strcpy(job->url,cfg.url);
    strcpy(job->key,cfg.key);
    snprintf(job->path,sizeof(job->path),"/api/v1/printers/%d/camera/stream?fps=10%s%s",
             target,token ? "&token=" : "",token ? cam_token : "");
    locked();
    bool wanted = stream_current_locked(job);
    if (wanted) cam.running = true;
    unlocked();
    if (wanted && xTaskCreate(stream_worker,"bb_mjpeg",6144,job,3,NULL)==pdPASS) return true;
    locked();
    cam.running = false;
    unlocked();
    wipe(job,sizeof(*job));
    free(job);
    return !wanted;
}
