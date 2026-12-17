#include <assert.h>
#include <stdio.h>
#include "../mjpeg.h"
static bool reader(void *ctx,void *dst,size_t n)
{
    return fread(dst,1,n,ctx)==n;
}
static void test(const char *input, int chunk, int frames)
{
    FILE *f=tmpfile();
    assert(f);
    size_t left=strlen(input);
    while(left) {
        size_t n=chunk && left>(size_t)chunk ? (size_t)chunk : left;
        if(chunk) fprintf(f,"%zx;ext=1\r\n",n);
        fwrite(input,1,n,f);
        if(chunk) fputs("\r\n",f);
        input+=n;left-=n;
    }
    if(chunk) fputs("0\r\n\r\n",f);
    rewind(f);
    mjpeg_reader_t r={.read=reader,.ctx=f,.chunked=chunk>0};
    size_t len;
    char buf[8];
    while(mjpeg_part(&r,sizeof(buf),&len) && mjpeg_take(&r,buf,len)) {
        assert(len==5 && !memcmp(buf,"12345",5));
        frames--;
    }
    assert(frames==0);
    fclose(f);
}
#define HEADER "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: "
#define PART HEADER "5\r\n\r\n12345\r\n"
int main(int argc,char **argv)
{
    if(argc==2) {
        mjpeg_reader_t r={.read=reader,.ctx=stdin,.chunked=true};
        for(int i=0;i<atoi(argv[1]);i++){
            size_t n;
            assert(mjpeg_part(&r,384*1024,&n));
            uint8_t *data=malloc(n);
            assert(data && mjpeg_take(&r,data,n));
            assert(data[0]==255 && data[1]==216 && data[n-2]==255 && data[n-1]==217);
            free(data);
        }
        puts("PASS live multipart JPEG");
        return 0;
    }
    for(int c=0;c<160;c++) {
        test(PART PART,c,2);
        test(HEADER "5\r\n\r\n12",c,0);
        test(HEADER "99999999999999999999\r\n\r\n12345",c,0);
        test(HEADER "5\r\nContent-Length: 5\r\n\r\n12345",c,0);
        test(HEADER "5a\r\n\r\n12345",c,0);
        test("--f\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\n12345",c,0);
    }
    puts("PASS 960 multipart cases, including fragmented HTTP chunks and invalid frames");
}
