#include "bambu_status_stream.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const char *name = "多色打印测试_第一组_模型主体与底座_第二版_加厚外壁_细节优化_长文件名_测试样件";
    char report[512], file[256];
    int bytes = snprintf(file, sizeof file, "%s.gcode.3mf", name);
    assert(bytes > 96 && (size_t)bytes < sizeof file);
    int n = snprintf(report, sizeof report,
                     "{\"print\":{\"subtask_name\":\"%s\",\"gcode_file\":\"%s\"}}", name, file);
    assert(n > 0 && (size_t)n < sizeof report);
    bambu_status_stream_t parser;
    bambu_status_t status = {0};
    bambu_status_stream_begin(&parser, n);
    for (int i = 0; i < n; ++i) assert(bambu_status_stream_feed(&parser, report + i, 1));
    assert(bambu_status_stream_finish(&parser, &status));
    assert(!strcmp(name, status.task_name));
    assert(!strcmp(file, status.gcode_file));
    puts("PASS fragmented UTF-8 task and 3MF filename");
}
