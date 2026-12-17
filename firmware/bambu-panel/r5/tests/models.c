#include "bambu_model.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    assert(bambu_model_from_devmodel("N6")==BAMBU_MODEL_X2D);
    assert(bambu_model_from_devmodel("N10")==BAMBU_MODEL_H3C);
    assert(bambu_model_from_devmodel("Bambu Lab X2D")==BAMBU_MODEL_X2D);
    assert(bambu_model_from_devmodel("Bambu Lab H3C")==BAMBU_MODEL_H3C);
    assert(bambu_model_from_nvs(11)==BAMBU_MODEL_OTHER);
    assert(bambu_model_camera_tcp_jpeg(BAMBU_MODEL_P1S));
    assert(bambu_model_camera_tcp_jpeg(BAMBU_MODEL_A1));
    for(int i=1;i<BAMBU_MODEL_COUNT;i++){
        assert(bambu_model_from_ui_index(bambu_model_to_ui_index(i))==(bambu_model_t)i);
        assert(bambu_model_from_nvs(bambu_model_to_nvs(i))==(bambu_model_t)i);
        assert(bambu_model_camera_rtsp(i)==(i==BAMBU_MODEL_X2D || i==BAMBU_MODEL_H3C));
    }
    puts("PASS X2D/H3C discovery, camera routing and stored model IDs");
}
