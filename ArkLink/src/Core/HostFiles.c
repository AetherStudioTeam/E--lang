#include "ArkLink/HostFiles.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#include <errno.h>
#include <stdlib.h>
#include <wchar.h>
FILE* ark_file_open_utf8(const char* path,const char* mode){
    if(!path||!mode){errno=EINVAL;return NULL;}
    int paths=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,NULL,0);
    int modes=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,mode,-1,NULL,0);
    if(paths<=0||modes<=0){errno=EINVAL;return NULL;}
    wchar_t* wide_path=malloc((size_t)paths*sizeof(*wide_path));
    wchar_t* wide_mode=malloc((size_t)modes*sizeof(*wide_mode));
    if(!wide_path||!wide_mode){free(wide_path);free(wide_mode);errno=ENOMEM;return NULL;}
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,wide_path,paths)||
       !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,mode,-1,wide_mode,modes)){
        free(wide_path);free(wide_mode);errno=EINVAL;return NULL;
    }
    /* Extended absolute names preserve long paths and UNC roots even when
       the caller has no Windows long-path-aware application manifest. */
    if(!(wide_path[0]==L'\\'&&wide_path[1]==L'\\'&&
         (wide_path[2]==L'?'||wide_path[2]==L'.')&&wide_path[3]==L'\\')){
        DWORD capacity=GetFullPathNameW(wide_path,0,NULL,NULL);
        wchar_t* absolute=capacity?malloc(((size_t)capacity+1)*sizeof(*absolute)):NULL;
        if(!absolute){free(wide_path);free(wide_mode);errno=capacity?ENOMEM:EINVAL;return NULL;}
        DWORD size=GetFullPathNameW(wide_path,capacity+1,absolute,NULL);
        if(!size||size>capacity){free(absolute);free(wide_path);free(wide_mode);errno=EINVAL;return NULL;}
        size_t prefix=absolute[0]==L'\\'&&absolute[1]==L'\\'?8:4;
        wchar_t* extended=malloc(((size_t)size+prefix+1)*sizeof(*extended));
        if(!extended){free(absolute);free(wide_path);free(wide_mode);errno=ENOMEM;return NULL;}
        wcscpy(extended,prefix==8?L"\\\\?\\UNC\\":L"\\\\?\\");
        wcscpy(extended+prefix,absolute+(prefix==8?2:0));
        free(absolute);free(wide_path);wide_path=extended;
    }
    FILE* file=_wfopen(wide_path,wide_mode);free(wide_path);free(wide_mode);return file;
}
int ark_file_publish_utf8(const char* path,const void* data,size_t size){
    int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,NULL,0);if(count<=0){return 0;}
    wchar_t* output=malloc((size_t)count*sizeof(*output));if(!output){return 0;}
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,output,count)){free(output);return 0;}
    DWORD needed=GetFullPathNameW(output,0,NULL,NULL);wchar_t* absolute=needed?malloc(((size_t)needed+1)*sizeof(*absolute)):NULL;
    if(!absolute||!GetFullPathNameW(output,needed+1,absolute,NULL)){free(absolute);free(output);return 0;}
    free(output);size_t prefix=absolute[0]==L'\\'&&absolute[1]==L'\\'?8:4;
    int extended=absolute[0]==L'\\'&&absolute[1]==L'\\'&&absolute[2]==L'?'&&absolute[3]==L'\\';
    size_t length=wcslen(absolute);output=malloc((length+prefix+1)*sizeof(*output));if(!output){free(absolute);return 0;}
    if(extended){wcscpy(output,absolute);}else{wcscpy(output,prefix==8?L"\\\\?\\UNC\\":L"\\\\?\\");wcscpy(output+prefix,absolute+(prefix==8?2:0));}free(absolute);
    wchar_t* temporary=malloc((wcslen(output)+64)*sizeof(*temporary));if(!temporary){free(output);return 0;}
    HANDLE file=INVALID_HANDLE_VALUE;DWORD process=GetCurrentProcessId();
    for(unsigned attempt=0;attempt<128;++attempt){swprintf(temporary,wcslen(output)+64,L"%ls.krt-tmp-%lu-%llu-%u",output,(unsigned long)process,(unsigned long long)GetTickCount64(),attempt);
        file=CreateFileW(temporary,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);if(file!=INVALID_HANDLE_VALUE){break;}
        if(GetLastError()!=ERROR_FILE_EXISTS&&GetLastError()!=ERROR_ALREADY_EXISTS){break;}}
    int ok=file!=INVALID_HANDLE_VALUE;size_t position=0;
    while(ok&&position<size){DWORD request=(DWORD)(size-position>0x7fffffffu?0x7fffffffu:size-position),written=0;
        if(!WriteFile(file,(const char*)data+position,request,&written,NULL)||!written){ok=0;break;}position+=written;}
    if(ok&&!FlushFileBuffers(file)){ok=0;}if(file!=INVALID_HANDLE_VALUE&&!CloseHandle(file)){ok=0;}
    if(ok&&!MoveFileExW(temporary,output,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){ok=0;}
    if(!ok&&file!=INVALID_HANDLE_VALUE){DeleteFileW(temporary);}free(temporary);free(output);return ok;
}
#else
#include <fcntl.h>
#include <unistd.h>
FILE* ark_file_open_utf8(const char* path,const char* mode){return fopen(path,mode);}
int ark_file_publish_utf8(const char* path,const void* data,size_t size){
    size_t length=strlen(path);if(length>SIZE_MAX-64){return 0;}char* temporary=malloc(length+64);if(!temporary){return 0;}
    int file=-1;for(unsigned attempt=0;attempt<128;++attempt){snprintf(temporary,length+64,"%s.krt-tmp-%ld-%u",path,(long)getpid(),attempt);file=open(temporary,O_WRONLY|O_CREAT|O_EXCL,0666);if(file>=0||errno!=EEXIST){break;}}
    int ok=file>=0;size_t position=0;
    while(ok&&position<size){size_t request=size-position>0x7fffffffu?0x7fffffffu:size-position;ssize_t written=write(file,(const char*)data+position,request);if(written<0&&errno==EINTR){continue;}if(written<=0){ok=0;break;}position+=(size_t)written;}
    if(ok&&fsync(file)!=0){ok=0;}if(file>=0&&close(file)!=0){ok=0;}if(ok&&rename(temporary,path)!=0){ok=0;}
    if(!ok&&file>=0){unlink(temporary);}free(temporary);return ok;
}
#endif
