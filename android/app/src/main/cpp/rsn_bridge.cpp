#include <jni.h>
#include <unarr.h>
#include <cstring>
#include <memory>
#include <vector>
#include <stdexcept>
#include <strings.h>

// Return UTF-8 names as bytes (not JNI modified UTF-8), followed by SPC bytes.
// Consume intervening members in order to preserve the solid dictionary.
extern "C" JNIEXPORT void JNICALL
Java_com_fmspc_player_NativeBridge_nativeReadRsn(JNIEnv* env,jobject,jbyteArray input,jobject list) {
    try {
        auto len=env->GetArrayLength(input);
        if (len<=0 || len>32*1024*1024) throw std::runtime_error("Invalid RSN size");
        std::vector<jbyte> bytes(len);
        env->GetByteArrayRegion(input,0,len,bytes.data());
        if (env->ExceptionCheck()) return;
        std::unique_ptr<ar_stream,decltype(&ar_close)> stream(ar_open_memory(bytes.data(),len),ar_close);
        if (!stream) throw std::bad_alloc();
        std::unique_ptr<ar_archive,decltype(&ar_close_archive)> rar(ar_open_rar_archive(stream.get()),ar_close_archive);
        if (!rar) throw std::runtime_error("Cannot open RSN");
        auto add=env->GetMethodID(env->GetObjectClass(list),"add","(Ljava/lang/Object;)Z");
        if (!add) return;
        auto append=[&](const void* data,size_t size) {
            auto array=env->NewByteArray(jsize(size));
            if (!array) return false;
            env->SetByteArrayRegion(array,0,jsize(size),static_cast<const jbyte*>(data));
            if (!env->ExceptionCheck()) env->CallBooleanMethod(list,add,array);
            env->DeleteLocalRef(array);
            return !env->ExceptionCheck();
        };
        size_t total=0;
        std::vector<unsigned char> block;
        while (ar_parse_entry(rar.get())) {
            auto name=ar_entry_get_name(rar.get());
            auto size=ar_entry_get_size(rar.get());
            if (!name || size>16*1024*1024 || (total+=size)>32*1024*1024)
                throw std::runtime_error("Invalid or oversized RSN");
            if (!size) continue;
            block.resize(size);
            if (!ar_entry_uncompress(rar.get(),block.data(),size))
                throw std::runtime_error("Cannot decompress RSN member");
            auto n=std::strlen(name);
            if (n>4 && !strcasecmp(name+n-4,".spc")) {
                if (size<0x10180) throw std::runtime_error("Invalid SPC in RSN");
                if (!append(name,n) || !append(block.data(),size)) return;
            }
        }
        if (!ar_at_eof(rar.get())) throw std::runtime_error("Broken RSN archive");
    } catch (const std::exception& e) {
        if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/io/IOException"),e.what());
    }
}
