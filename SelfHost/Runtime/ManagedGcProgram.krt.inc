namespace;
static int64 __KrtGcRoots;
static int64 __KrtGcRootCache;
static int64 __KrtGcThreads;
static int64 __KrtGcReaders;
static int64 __KrtGcWriting;
static int64 __KrtGcSignal;
static int64 __KrtGcRestorer;
static int64 __KrtGcBusy;
static int64 __KrtGcLiveBytes;
static int64 __KrtGcLiveObjects;
static int64 __KrtGcNextBytes;
static int64 __KrtGcCollections;
static int64 __KrtGcReclaimed;
static int64 __KrtGcFinalizerErrors;
static int64 __KrtGcDisabled;
static int64 __KrtGcSnapshotFailures;
// A range belongs only to this collector's immutable payload snapshot. Zero
// identity disables the fast rejection, including standalone helper callers.
static int64 __KrtGcSnapshotIndex;
static int64 __KrtGcSnapshotCount;
static int64 __KrtGcSnapshotLower;
static int64 __KrtGcSnapshotUpper;

// Raw metadata has no managed pointers except explicit root ranges. Keeping
// allocator bookkeeping separate lets unreachable cycles be collected.
// Called only after an exact permanent root is committed, with the registry held.
// -1 reserves the sole optional mapping attempt and also disables failed attempts.
void __KrtGcRememberRoot(int64 address,int64 bytes){
    if(!__krt_is_native_runtime()){return;}
    int64 cache_address=(int64)&__KrtGcRootCache;
    int64 cache=__krt_atomic_compare_exchange(cache_address,0,0);
    if(cache<0){return;}
    try{
        if(cache==0){
            if(__krt_atomic_compare_exchange(cache_address,0,-1)!=0){return;}
            cache=__KrtPlatformMap(4096);
            if(cache<=0){return;}
            unsafe(using krt.mem;){int64* slots=(int64*)cache;int64 index=0;
                while(index<512){slots[index]=0;index++;}}
            if(__krt_atomic_compare_exchange(cache_address,-1,cache)!=-1){
                __KrtPlatformUnmap(cache,4096);return;
            }
        }
        unsafe(using krt.mem;){
            int64 slot=cache+((((address>>3)^(address>>16))&255)*16);
            if(__krt_atomic_compare_exchange(slot,0,0)==0){
                ((int64*)slot)[1]=bytes;
                __krt_atomic_compare_exchange(slot,0,address);
            }
        }
    }catch{}
}
void __KrtManagedRegisterRoot(int64 address,int64 bytes){
    if(address==0||bytes<=0||bytes>9223372036854775807-address){return;}
    if(__krt_is_native_runtime()){
        int64 cache=__krt_atomic_compare_exchange((int64)&__KrtGcRootCache,0,0);
        if(cache>0){unsafe(using krt.mem;){
            int64 slot=cache+((((address>>3)^(address>>16))&255)*16);
            if(__krt_atomic_compare_exchange(slot,0,0)==address&&((int64*)slot)[1]==bytes){return;}
        }}
    }
    int64 registry_token=__KrtManagedAcquireRegistryOwned();
    int64 record=__KrtGcRoots;
    unsafe(using krt.mem;){
        while(record!=0){int64* root=(int64*)record;
            if(root[0]==address&&root[1]==bytes){
                if(__krt_is_native_runtime()){__KrtGcRememberRoot(address,bytes);}
                __KrtManagedReleaseRegistryOwned(registry_token);return;
            }
            record=root[2];
        }
        record=__KrtPlatformMap(32);
        if(record!=0){int64* root=(int64*)record;root[0]=address;root[1]=bytes;root[2]=__KrtGcRoots;__KrtGcRoots=record;}
    }
    if(record!=0&&__krt_is_native_runtime()){__KrtGcRememberRoot(address,bytes);}
    __KrtManagedReleaseRegistryOwned(registry_token);
    if(record==0){throw (int32)-2147483644;}
}
int64 __KrtGcHex(byte value){
    if(value>=48&&value<=57){return value-48;}
    if(value>=97&&value<=102){return value-87;}
    if(value>=65&&value<=70){return value-55;}
    return -1;
}
int64 __KrtGcMappingEnd(int64 pointer){
    int64 file=syscall(2,(int64)"/proc/self/maps",0,0,0,0,0);
    if(file<0){return 0;}
    int64 buffer=__KrtPlatformMap(4096);if(buffer==0){syscall(3,file,0,0,0,0,0);return 0;}
    int64 first=0;int64 last=0;int32 phase=0;int64 result=0;
    try{unsafe(using krt.mem;){
        while(result==0){
            int64 count=syscall(0,file,buffer,4096,0,0,0);if(count<=0){break;}
            int64 index=0;byte* data=(byte*)buffer;
            while(index<count){
                byte value=data[index];int64 digit=__KrtGcHex(value);
                if(value==10){first=0;last=0;phase=0;}
                else if(phase==0&&digit>=0){first=first*16+digit;}
                else if(phase==0&&value==45){phase=1;}
                else if(phase==1&&digit>=0){last=last*16+digit;}
                else if(phase==1&&value==32){if(pointer>=first&&pointer<last){result=last;break;}phase=2;}
                else if(phase<2){phase=2;}
                index++;
            }
        }
    }
    return result;}finally{__KrtPlatformUnmap(buffer,4096);syscall(3,file,0,0,0,0,0);}
}
// Numeric TIDs identify a current lookup, not a thread lifetime. The held proc
// directory / Windows handle names the original kernel object even after a
// different thread acquires the same numeric ID. Metadata never owns GC roots.
int64 __KrtGcLifetimeOpen(int64 tid){
    if(__krt_target_windows()){return __KrtGcThreadOpenWindows(tid);}
    unsafe(using krt.mem;){
        byte* path=stackalloc byte[64];byte* prefix=(byte*)(int64)"/proc/self/task/";
        int32 index=0;while(index<16){path[index]=prefix[index];index++;}
        int32 end=63;path[end]=0;int64 number=tid;
        if(number<=0){return 0;}
        while(number>0&&end>16){end--;path[end]=(byte)(48+number%10);number/=10;}
        while(end<64){path[index]=path[end];index++;end++;}
        int64 file=syscall(2,(int64)path,589824,0,0,0,0);
        return file<0?0:file+1;
    }
}
// 1 live, 0 dead, -1 unknown. An OS error must never turn a live thread into
// a dead record, so unreadable identities abort a snapshot without sweeping.
int32 __KrtGcLifetimeState(int64 identity){
    if(identity==0){return -1;}
    if(__krt_target_windows()){return __KrtGcThreadStateWindows(identity);}
    int64 flags=syscall(72,identity-1,3,0,0,0,0);if(flags<0){return -1;}
    if((flags&2097152)!=0){
        // Earlier protocol-6 producers held O_PATH directory descriptors.
        // Keep accepting them: their original openat check remains valid.
        int64 file=syscall(257,identity-1,(int64)"stat",524288,0,0,0);
        if(file>=0){syscall(3,file,0,0,0,0,0);return 1;}
        return file==-2||file==-3?0:-1;
    }
    // A readable proc task directory can be checked with the held descriptor,
    // even when the process has exhausted its file descriptor budget. fstat
    // alone cannot distinguish a live task from the same inode after exit.
    if(syscall(8,identity-1,0,0,0,0,0)<0){return -1;}
    unsafe(using krt.mem;){
        byte* entries=stackalloc byte[512];int64 bytes=syscall(217,identity-1,(int64)entries,512,0,0,0);
        if(bytes>0){return 1;}return bytes==-2||bytes==-3?0:-1;
    }
}
void __KrtGcLifetimeClose(int64 identity){
    if(identity==0){return;}
    if(__krt_target_windows()){__KrtGcThreadCloseWindows(identity);}else{syscall(3,identity-1,0,0,0,0,0);}
}
void __KrtGcReadersChange(int64 change){
    int64 address=(int64)&__KrtGcReaders;
    while(true){int64 previous=__krt_atomic_compare_exchange(address,0,0);
        if(__krt_atomic_compare_exchange(address,previous,previous+change)==previous){break;}}
    if(change<0){__KrtPlatformWake(address);}
}
void __KrtGcWriteBegin(){
    __krt_atomic_compare_exchange((int64)&__KrtGcWriting,0,1);
    while(true){int64 readers=__krt_atomic_compare_exchange((int64)&__KrtGcReaders,0,0);
        if(readers==0){return;}__KrtPlatformWait((int64)&__KrtGcReaders,readers);}
}
void __KrtGcWriteEnd(){__krt_atomic_compare_exchange((int64)&__KrtGcWriting,1,0);}
int64 __KrtGcThread(int64 tid){
    int64 record=__KrtGcThreads;
    unsafe(using krt.mem;){while(record!=0){int64* data=(int64*)record;if(data[1]==tid&&data[4]!=3){return record;}record=data[0];}}
    return 0;
}
// Called with the registry held. Readers protect list traversal, while the OS
// lifetime test guarantees no code in the retired thread can still use its
// record. In particular a parked signal handler is always a live OS thread.
void __KrtGcRetireThreads(){
    __KrtGcWriteBegin();
    try{unsafe(using krt.mem;){
        int64 previous=0;int64 record=__KrtGcThreads;
        while(record!=0){int64* data=(int64*)record;int64 next=data[0];
            if(data[2]==0&&__KrtGcLifetimeState(data[34])==0){
                data[4]=3;if(previous==0){__KrtGcThreads=next;}else{((int64*)previous)[0]=next;}
                __KrtGcLifetimeClose(data[34]);__KrtPlatformUnmap(record,512);
            }else{previous=record;}
            record=next;
        }
    }}finally{__KrtGcWriteEnd();}
}
int64 __KrtGcAddThread(int64 tid){
    int64 record=__KrtGcThread(tid);
    if(record!=0){unsafe(using krt.mem;){int32 state=__KrtGcLifetimeState(((int64*)record)[34]);
        if(state==1){return record;}if(state<0){return 0;}((int64*)record)[4]=3;}}
    __KrtGcRetireThreads();
    int64 identity=__KrtGcLifetimeOpen(tid);if(identity==0){return 0;}
    record=__KrtPlatformMap(512);if(record==0){__KrtGcLifetimeClose(identity);return 0;}
    __KrtGcWriteBegin();
    try{unsafe(using krt.mem;){int64* data=(int64*)record;data[0]=__KrtGcThreads;data[1]=tid;data[34]=identity;__KrtGcThreads=record;}}
    finally{__KrtGcWriteEnd();}
    return record;
}
int64 __KrtManagedThreadState(){
    int64 registry_token=__KrtManagedAcquireRegistryOwned();int64 record=0;
    try{record=__KrtGcAddThread(registry_token);}finally{__KrtManagedReleaseRegistryOwned(registry_token);}
    if(record==0){throw (int32)-2147483644;}return record;
}
// Only the traversal is a list reader. A handler parked on its own record
// leaves this short critical section first, so writers never wait for parked
// readers. Releasing a dead record remains safe after resume: its kernel task
// must be gone, and every concurrent traversal must have left the list.
void __KrtGcSignalHandler(int64 signal,int64 information,int64 context){
    __KrtGcReadersChange(1);
    if(__krt_atomic_compare_exchange((int64)&__KrtGcWriting,0,0)!=0){__KrtGcReadersChange(-1);return;}
    int64 record=__KrtGcThread(__KrtPlatformThreadId());
    __KrtGcReadersChange(-1);
    if(record==0){return;}
    unsafe(using krt.mem;){
        int64* data=(int64*)record;
        if(__krt_atomic_compare_exchange(record+32,1,1)!=1){return;}
        int64* registers=(int64*)(context+40);int32 index=0;
        while(index<23){data[6+index]=registers[index];index++;}
        data[5]=registers[15];
        if(__krt_atomic_compare_exchange(record+32,1,2)!=1){return;}
        __KrtPlatformWake(record+32);
        while(__krt_atomic_compare_exchange(record+32,2,2)==2){__KrtPlatformWait(record+32,2);}
    }
}
bool __KrtGcInstallSignal(){
    if(__KrtGcSignal!=0){return true;}
    if(__KrtGcRestorer==0){
        int64 page=__KrtPlatformMap(4096);if(page==0){return false;}
        unsafe(using krt.mem;){byte* code=(byte*)page;code[0]=184;code[1]=15;code[2]=0;code[3]=0;code[4]=0;code[5]=15;code[6]=5;code[7]=15;code[8]=11;}
        if(__KrtPlatformExecutable(page,4096)!=0){__KrtPlatformUnmap(page,4096);return false;}__KrtGcRestorer=page;
    }
    unsafe(using krt.mem;){
        int64* previous=stackalloc int64[4];int64* action=stackalloc int64[4];
        action[0]=(int64)&__KrtGcSignalHandler;
        action[1]=335544324;action[2]=__KrtGcRestorer;action[3]=0;
        int64 signal=64;
        while(signal>=34){
            if(syscall(13,signal,(int64)action,(int64)previous,8,0,0)==0){
                if(previous[0]==0){__KrtGcSignal=signal;return true;}
                syscall(13,signal,(int64)previous,0,8,0,0);
            }
            signal--;
        }
    }
    return false;
}
bool __KrtGcEnumerateThreads(){
    int64 file=syscall(2,(int64)"/proc/self/task",0,0,0,0,0);
    if(file<0){return false;}
    int64 buffer=__KrtPlatformMap(4096);if(buffer==0){syscall(3,file,0,0,0,0,0);return false;}
    bool ok=true;
    try{unsafe(using krt.mem;){
        while(ok){
            int64 count=syscall(217,file,buffer,4096,0,0,0);if(count==0){break;}if(count<0){ok=false;break;}
            int64 index=0;byte* bytes=(byte*)buffer;
            while(index<count){
                if(count-index<20){ok=false;break;}
                int64 size=(int64)*(uint16*)(buffer+index+16);if(size<20||size>count-index){ok=false;break;}
                int64 cursor=index+19;int64 tid=0;
                while(cursor<index+size&&bytes[cursor]>=48&&bytes[cursor]<=57){tid=tid*10+bytes[cursor]-48;cursor++;}
                if(tid>0&&cursor<index+size&&bytes[cursor]==0&&__KrtGcAddThread(tid)==0){ok=false;break;}
                index+=size;
            }
        }
    }
    return ok;}finally{__KrtPlatformUnmap(buffer,4096);syscall(3,file,0,0,0,0,0);}
}
void __KrtGcResumeThreads(){
    if(__krt_target_windows()){__KrtGcResumeWindows();return;}
    int64 record=__KrtGcThreads;
    unsafe(using krt.mem;){
        while(record!=0){int64* data=(int64*)record;int64 state=data[4];if(state==1||state==2){__krt_atomic_compare_exchange(record+32,state,0);__KrtPlatformWake(record+32);}record=data[0];}
    }
}
bool __KrtGcPauseThreads(int64 owner,int64 stack){
    if(__krt_target_windows()){return __KrtGcPauseWindows(owner,stack);}
    if(!__KrtGcInstallSignal()||!__KrtGcEnumerateThreads()){return false;}
    int64 pid=syscall(39,0,0,0,0,0,0);int64 record=__KrtGcThreads;
    unsafe(using krt.mem;){
        while(record!=0){
            int64* data=(int64*)record;
            int32 lifetime=__KrtGcLifetimeState(data[34]);
            if(lifetime<0){__KrtGcResumeThreads();return false;}
            if(lifetime==0){data[4]=3;record=data[0];continue;}
            if(data[1]==owner){data[5]=stack;data[4]=2;}
            else{
                data[4]=1;
                int64 sent=syscall(234,pid,data[1],__KrtGcSignal,0,0,0);if(sent==-3){data[4]=3;}else if(sent<0){__KrtGcResumeThreads();return false;}
            }
            record=data[0];
        }
        // A second enumeration catches threads created while the first snapshot
        // was being taken. If any live thread has not parked, this attempt aborts.
        int64 previous_head=__KrtGcThreads;
        if(!__KrtGcEnumerateThreads()||previous_head!=__KrtGcThreads){__KrtGcResumeThreads();return false;}
        int64* timeout=stackalloc int64[2];timeout[0]=0;timeout[1]=10000000;
        record=__KrtGcThreads;
        while(record!=0){
            int64* data=(int64*)record;int32 attempts=0;
            while(__krt_atomic_compare_exchange(record+32,1,1)==1&&attempts<100){syscall(202,record+32,128,1,(int64)timeout,0,0);attempts++;}
            if(data[4]==0||data[4]==1){__KrtGcResumeThreads();return false;}
            if(data[4]==2){
                data[3]=__KrtGcMappingEnd(data[5]);
                if(data[3]==0||data[3]<data[5]){__KrtGcResumeThreads();return false;}
            }
            record=data[0];
        }
    }
    return true;
}
void __KrtGcSnapshotClear(){
    __KrtGcSnapshotIndex=0;__KrtGcSnapshotCount=0;
    __KrtGcSnapshotLower=0;__KrtGcSnapshotUpper=0;
}
void __KrtGcSnapshotPrepare(int64 index,int64 count){
    __KrtGcSnapshotClear();
    if(index==0||count<=0){return;}
    int64 lower=9223372036854775807;int64 upper=0;
    unsafe(using krt.mem;){
        int64* entries=(int64*)index;int64 position=0;
        while(position<count){
            int64 entry=entries[position];if(entry==0){return;}
            int64* node=(int64*)entry;int64 start=node[0];int64 bytes=node[1];
            // A zero-sized allocation still retains its exact base pointer.
            // Invalid metadata or an unrepresentable exclusive end leaves
            // every query on the original conservative lookup path.
            if(start<=0||bytes<0){return;}
            int64 extent=bytes==0?1:bytes;
            if(extent>9223372036854775807-start){return;}
            int64 end=start+extent;
            if(start<lower){lower=start;}if(end>upper){upper=end;}
            position++;
        }
    }
    __KrtGcSnapshotLower=lower;__KrtGcSnapshotUpper=upper;
    __KrtGcSnapshotCount=count;__KrtGcSnapshotIndex=index;
}
void __KrtGcSift(int64 index,int64 length,int64 root){
    unsafe(using krt.mem;){
        int64* entries=(int64*)index;
        while(root<length/2){
            int64 child=root*2+1;
            if(child+1<length&&((int64*)entries[child])[0]<((int64*)entries[child+1])[0]){child++;}
            if(((int64*)entries[root])[0]>=((int64*)entries[child])[0]){return;}
            int64 saved=entries[root];entries[root]=entries[child];entries[child]=saved;root=child;
        }
    }
}
void __KrtGcSort(int64 index,int64 length){
    int64 root=length/2;
    while(root>0){root--;__KrtGcSift(index,length,root);}
    unsafe(using krt.mem;){
        int64* entries=(int64*)index;
        while(length>1){length--;int64 saved=entries[0];entries[0]=entries[length];entries[length]=saved;__KrtGcSift(index,length,0);}
    }
}
// The mark queue is unused until snapshot sorting returns. Reuse its
// already mapped count*8 bytes; each pass needs only 256 stack counters.
// Stable low-to-high byte passes sort signed keys by biasing the final byte.
// Eight passes return the result to index, without a copy or managed call.
void __KrtGcSortSnapshot(int64 index,int64 count,int64 work){
    if(count<=1){return;}
    unsafe(using krt.mem;){
        int64* source=(int64*)index;int64* target=(int64*)work;
        int64* counters=stackalloc int64[256];int64 pass=0;
        while(pass<8){
            int64 bucket=0;while(bucket<256){counters[bucket]=0;bucket++;}
            int64 shift=pass*8;int64 position=0;
            while(position<count){
                int64 key=((int64*)source[position])[0];bucket=(key>>shift)&255;
                if(pass==7){bucket=bucket^128;}
                counters[bucket]++;position++;
            }
            int64 total=0;bucket=0;
            while(bucket<256){int64 size=counters[bucket];counters[bucket]=total;total+=size;bucket++;}
            position=0;
            while(position<count){
                int64 entry=source[position];int64 key=((int64*)entry)[0];bucket=(key>>shift)&255;
                if(pass==7){bucket=bucket^128;}
                target[counters[bucket]]=entry;counters[bucket]++;position++;
            }
            int64* saved=source;source=target;target=saved;pass++;
        }
    }
}
void __KrtGcMark(int64 pointer,int64 index,int64 count,int64 work,ref int64 depth){
    if(pointer<0){pointer=pointer&9223372036854775807;}
    if(pointer==0||count==0){return;}
    if(__KrtGcSnapshotIndex==index&&__KrtGcSnapshotCount==count&&
       __KrtGcSnapshotUpper>__KrtGcSnapshotLower&&
       (pointer<__KrtGcSnapshotLower||pointer>=__KrtGcSnapshotUpper)){return;}
    unsafe(using krt.mem;){
        int64* entries=(int64*)index;int64 low=0;int64 high=count;
        while(low<high){int64 middle=low+(high-low)/2;if(((int64*)entries[middle])[0]<=pointer){low=middle+1;}else{high=middle;}}
        if(low==0){return;}int64 entry=entries[low-1];int64* node=(int64*)entry;
        if(node[10]!=0||pointer<node[0]||(pointer!=node[0]&&pointer-node[0]>=node[1])){return;}
        node[10]=1;((int64*)work)[depth]=entry;depth++;
    }
}
void __KrtGcMarkRange(int64 address,int64 bytes,int64 index,int64 count,int64 work,ref int64 depth){
    if(address==0||bytes<8){return;}
    unsafe(using krt.mem;){
        int64 cursor=0;
        while(cursor<=bytes-8){
            // Keep every original word load, including an empty mark table.
            int64 pointer=*(int64*)(address+cursor);
            if(pointer<0){pointer=pointer&9223372036854775807;}
            bool candidate=pointer!=0&&count!=0;
            // Read the current identity and bounds for this word. Mark can
            // write caller-supplied work/depth, so retain aliasing semantics.
            if(candidate&&__KrtGcSnapshotIndex==index&&__KrtGcSnapshotCount==count&&
               __KrtGcSnapshotUpper>__KrtGcSnapshotLower&&
               (pointer<__KrtGcSnapshotLower||pointer>=__KrtGcSnapshotUpper)){candidate=false;}
            if(candidate){__KrtGcMark(pointer,index,count,work,ref depth);}
            cursor+=8;
        }
    }
}
// Stack mappings can be merged by the kernel while retaining inaccessible
// guard pages. Copy each page through the OS before examining its words; an
// unreadable page ends this contiguous thread stack. A failed first read or
// any other read error aborts collection, preserving every managed object.
bool __KrtGcMarkNativeStack(int64 address,int64 bytes,int64 buffer,int64 index,int64 count,int64 work,ref int64 depth){
    if(address==0||bytes<0||bytes>9223372036854775807-address){return false;}
    if(bytes<8){return true;}
    int64 cursor=0;int64 pid=__krt_target_windows()?0:syscall(39,0,0,0,0,0,0);
    unsafe(using krt.mem;){
        int64* local=stackalloc int64[2];int64* remote=stackalloc int64[2];
        while(cursor<=bytes-8){
            int64 length=4096-((address+cursor)&4095);if(length>bytes-cursor){length=bytes-cursor;}
            int64 copied=0;
            if(__krt_target_windows()){copied=__KrtPlatformReadMemory(address+cursor,buffer,length);}
            else{local[0]=buffer;local[1]=length;remote[0]=address+cursor;remote[1]=length;copied=syscall(310,pid,(int64)local,1,(int64)remote,1,0);}
            if(copied<=0){return cursor>0&&(copied==-14||(__krt_target_windows()&&copied==0));}
            if(copied>length){return false;}
            __KrtGcMarkRange(buffer,copied,index,count,work,ref depth);
            if(copied!=length){return true;}
            cursor+=length;
        }
    }
    return true;
}
void __KrtGcMarkRanges(int64 roots,int64 index,int64 count,int64 work,ref int64 depth){
    unsafe(using krt.mem;){while(roots!=0){int64* range=(int64*)roots;__KrtGcMarkRange(range[0],range[1],index,count,work,ref depth);roots=range[2];}}
}
void __KrtGcDrain(int64 index,int64 count,int64 work,ref int64 depth){
    unsafe(using krt.mem;){
        while(depth>0){
            depth--;int64* node=(int64*)((int64*)work)[depth];
            __KrtGcMark(node[3],index,count,work,ref depth);
            int64 edge=node[13];while(edge!=0){int64* link=(int64*)edge;if(link[1]>0){__KrtGcMark(((int64*)link[0])[0],index,count,work,ref depth);}edge=link[2];}
            __KrtGcMarkRange(node[0],node[1],index,count,work,ref depth);
        }
    }
}
// User callbacks are isolated from the snapshot lock. Their object and
// callback retain are released once even when the callback throws or deletes
// its own pinned/locked object.
void __KrtGcRunFinalizer(int64 entry,int64 pointer){
    int64 callback=0;bool running=false;
    __KrtManagedEnterRegistry();
    try{unsafe(using krt.mem;){int64* node=(int64*)entry;
        if(node[0]==pointer&&node[11]==1&&node[8]==0){callback=node[3];node[3]=0;node[11]=2;node[14]++;running=true;}
    }}finally{__KrtManagedExitRegistry();}
    try{if(callback!=0){unsafe(using krt.mem;){fn(int64)->void run=(fn(int64)->void)callback;run(pointer);}}}
    catch{__KrtManagedEnterRegistry();__KrtGcFinalizerErrors++;__KrtManagedExitRegistry();}
    finally{
        try{__KrtManagedReleaseCallback(callback);}
        catch{__KrtManagedEnterRegistry();__KrtGcFinalizerErrors++;__KrtManagedExitRegistry();}
        finally{if(running){__KrtManagedEnterRegistry();
            try{unsafe(using krt.mem;){((int64*)entry)[14]--;if(((int64*)entry)[8]!=0){__KrtManagedReleaseNode(entry);}}}
            finally{__KrtManagedExitRegistry();}
        }}
    }
}
// All roots and finalizer reachability are resolved before the commit point.
// An unsuccessful snapshot publishes no finalizer queue and performs no sweep.
// The outer finally owns every mapping, every suspend request, the registry
// acquisition and the busy flag, including exceptions from nested cleanup.
int64 __KrtManagedCollect(){
    int64 stack=__krt_gc_caller_stack();int64 registers=__krt_gc_saved_registers();int64 register_bytes=__krt_gc_saved_register_bytes();
    __KrtManagedEnterRegistry();
    if(__KrtGcBusy!=0||__KrtGcDisabled!=0){__KrtManagedExitRegistry();return 0;}
    __KrtGcBusy=1;int64 count=0;int64 reclaimed=0;int64 index=0;int64 work=0;int64 callbacks=0;int64 queued=0;int64 stack_buffer=0;
    bool held=true;bool pause_started=false;bool parked=false;bool committed=false;bool ok=true;
    try{
        if(__krt_is_native_runtime()){__KrtGcRetireThreads();}
        if(__KrtManagedTable==0){__KrtGcCollections++;__KrtGcNextBytes=67108864;return 0;}
        unsafe(using krt.mem;){
            int64* buckets=(int64*)__KrtManagedTable;int64 capacity=__KrtManagedTableCapacity;int64 bucket=0;
            while(bucket<capacity){int64 entry=buckets[bucket];while(entry!=0){int64* node=(int64*)entry;if(node[2]!=0){count++;node[10]=0;}entry=node[7];}bucket++;}
            if(count==0){__KrtGcCollections++;__KrtGcNextBytes=67108864;return 0;}
            if(count<=576460752303423487){index=__KrtPlatformMap(count*8);work=__KrtPlatformMap(count*8);callbacks=__KrtPlatformMap(count*16);}else{ok=false;}
            if(index==0||work==0||callbacks==0){ok=false;}
            if(ok&&__krt_is_native_runtime()){stack_buffer=__KrtPlatformMap(4096);if(stack_buffer==0){ok=false;}}
            if(ok){
                int64 position=0;bucket=0;
                while(bucket<capacity){int64 entry=buckets[bucket];while(entry!=0){int64* node=(int64*)entry;if(node[2]!=0){((int64*)index)[position]=entry;position++;}entry=node[7];}bucket++;}
                __KrtGcSnapshotPrepare(index,count);
                __KrtGcSortSnapshot(index,count,work);
                if(__krt_is_native_runtime()){
                    pause_started=true;parked=__KrtGcPauseThreads(__KrtPlatformThreadId(),stack);ok=parked;
                    if(parked){int64 owner=__KrtGcThread(__KrtPlatformThreadId());if(owner==0){ok=false;}else{int64* roots=(int64*)owner;int64 slot=0;while(slot<23){roots[6+slot]=0;slot++;}slot=0;while(slot<register_bytes/8){roots[6+slot]=((int64*)registers)[slot];slot++;}}}
                }
            }
            if(ok){
                int64 depth=0;__KrtGcMarkRanges(__KrtGcRoots,index,count,work,ref depth);
                if(parked){
                    int64 thread=__KrtGcThreads;
                    while(thread!=0&&ok){int64* data=(int64*)thread;if(data[4]==2){ok=__KrtGcMarkNativeStack(data[5],data[3]-data[5],stack_buffer,index,count,work,ref depth);__KrtGcMarkRange(thread+48,184,index,count,work,ref depth);__KrtGcMarkRange(thread+256,16,index,count,work,ref depth);}thread=data[0];}
                }
                if(ok){
                    int64 position=0;
                    while(position<count){int64 entry=((int64*)index)[position];int64* node=(int64*)entry;if(node[4]>node[12]||node[5]!=0||node[9]!=0||node[8]!=0){__KrtGcMark(node[0],index,count,work,ref depth);}position++;}
                    __KrtGcDrain(index,count,work,ref depth);position=0;
                    while(position<count){int64 entry=((int64*)index)[position];int64* node=(int64*)entry;
                        if(node[10]==0&&node[3]!=0&&node[11]==0){((int64*)callbacks)[queued*2]=entry;((int64*)callbacks)[queued*2+1]=node[0];queued++;__KrtGcMark(node[0],index,count,work,ref depth);}
                        position++;
                    }
                    __KrtGcDrain(index,count,work,ref depth);
                    // From here only validated bookkeeping stores and platform
                    // release primitives run until every sweep entry is done.
                    committed=true;position=0;
                    while(position<queued){((int64*)((int64*)callbacks)[position*2])[11]=1;position++;}
                    position=0;
                    while(position<count){int64 entry=((int64*)index)[position];int64* node=(int64*)entry;if(node[0]!=0&&node[10]==0&&node[8]==0){__KrtManagedReleaseOwnerPins(entry);}position++;}
                    position=0;
                    while(position<count){int64 entry=((int64*)index)[position];int64* node=(int64*)entry;if(node[0]!=0&&node[2]!=0&&node[10]==0&&node[8]==0){reclaimed+=node[1];__KrtManagedReleaseNode(entry);}position++;}
                    __KrtGcCollections++;__KrtGcReclaimed+=reclaimed;
                    __KrtGcNextBytes=__KrtGcLiveBytes+67108864;if(__KrtGcNextBytes<__KrtGcLiveBytes){__KrtGcNextBytes=9223372036854775807;}
                }
            }
        }
        if(!ok){__KrtGcSnapshotFailures++;__KrtGcNextBytes=__KrtGcLiveBytes+67108864;if(__KrtGcNextBytes<__KrtGcLiveBytes){__KrtGcNextBytes=9223372036854775807;}}
        if(pause_started){__KrtGcResumeThreads();pause_started=false;}
        __KrtManagedExitRegistry();held=false;
        int64 finalizer=0;
        while(finalizer<queued&&committed){
            unsafe(using krt.mem;){__KrtGcRunFinalizer(((int64*)callbacks)[finalizer*2],((int64*)callbacks)[finalizer*2+1]);}
            finalizer++;
        }
        return reclaimed;
    }catch{
        if(!committed){if(!held){__KrtManagedEnterRegistry();held=true;}__KrtGcSnapshotFailures++;}
        throw;
    }finally{
        // Invalidate before releasing the registry or any snapshot mapping.
        __KrtGcSnapshotClear();
        try{if(pause_started){__KrtGcResumeThreads();}}
        finally{
            if(held){__KrtManagedExitRegistry();held=false;}
            try{

                if(index!=0){__KrtPlatformUnmap(index,count*8);}if(work!=0){__KrtPlatformUnmap(work,count*8);}
                if(callbacks!=0){__KrtPlatformUnmap(callbacks,count*16);}if(stack_buffer!=0){__KrtPlatformUnmap(stack_buffer,4096);}
            }finally{__KrtManagedEnterRegistry();__KrtGcBusy=0;__KrtManagedExitRegistry();}
        }
    }
}
int64 __KrtManagedGcStat(int32 kind){
    int64 registry_token=__KrtManagedAcquireRegistryOwned();int64 value=0;
    if(kind==0){value=__KrtGcLiveBytes;}else if(kind==1){value=__KrtGcLiveObjects;}else if(kind==2){value=__KrtGcCollections;}else if(kind==3){value=__KrtGcReclaimed;}else if(kind==4){value=__KrtGcFinalizerErrors;}else if(kind==5){value=__KrtGcSnapshotFailures;}
    __KrtManagedReleaseRegistryOwned(registry_token);return value;
}
void __KrtManagedGcEnable(bool enabled){int64 registry_token=__KrtManagedAcquireRegistryOwned();__KrtGcDisabled=enabled?0:1;__KrtManagedReleaseRegistryOwned(registry_token);}
