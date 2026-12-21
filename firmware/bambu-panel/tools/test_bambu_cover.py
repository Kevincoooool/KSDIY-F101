"""Run the production admission and cancellation code on a host."""
from pathlib import Path
import subprocess, tempfile
src = (Path(__file__).resolve().parents[1] / 'src/bambu_panel/Common/bambu_job_cover.c').read_text()
def body(signature):
    i = src.index(signature)
    return src[i:src.index('\n}', i) + 2]
assert 'bool start = cover_available_locked();' in src
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'cover'
    code = '''
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <pthread.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define taskENTER_CRITICAL() pthread_mutex_lock(&lock)
#define taskEXIT_CRITICAL() pthread_mutex_unlock(&lock)
typedef struct {bool cancelled;} cover_req_t;
''' + src[src.index('static cover_req_t *s_cover_request;'):src.index('void bambu_job_cover_cancel(')] + body('void bambu_job_cover_set_standby(') + '''
int main(void) {
    for(int i=0;i<1000;i++){
        assert(cover_download_available());
        cover_req_t *req = calloc(1,sizeof(*req));
        assert(req);
        s_cover_request = req;
        assert(!bambu_job_cover_reserve_video());
        assert(cover_request_cancelled(req));
        if(i%2){
            bambu_job_cover_release_video();
            assert(!cover_download_available());
        }
        cover_request_release(req);
        if(!(i%2))assert(!cover_download_available());
        assert(bambu_job_cover_reserve_video());
        bambu_job_cover_set_standby(true);
        bambu_job_cover_set_standby(false);
        assert(!cover_download_available());
        bambu_job_cover_set_standby(true);
        bambu_job_cover_release_video();
        assert(!cover_download_available());
        bambu_job_cover_set_standby(false);
        assert(cover_download_available());
    }
}
'''
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-x','c','-','-o',binary],input=code,text=True,check=True)
    subprocess.run([binary],check=True)
    print("PASS 1000 cover cancellation, stop while draining, standby and re-entry cycles")
