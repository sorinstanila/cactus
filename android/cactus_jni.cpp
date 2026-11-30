#include <jni.h>
#include <string>
#include <vector>
#include "cactus_engine.h"
#include "jni_utf8.h"

struct TokenCallbackContext {
    JavaVM* jvm;
    jobject callback;
    jmethodID method;
    cactus_jni_utf8::StreamDecoder decoder{};
};

struct LogCallbackContext {
    JavaVM* jvm;
    jobject callback;
    jmethodID method;
};

static LogCallbackContext* g_log_callback_ctx = nullptr;

// Java strings are built from UTF-16 and read back as UTF-16, never through JNI's modified UTF-8
// (see jni_utf8.h for why).
static jstring new_jstring(JNIEnv* env, const std::u16string& s) {
    return env->NewString(reinterpret_cast<const jchar*>(s.data()), static_cast<jsize>(s.size()));
}

static jstring new_jstring_utf8(JNIEnv* env, const char* s) {
    if (!s) return nullptr;
    return new_jstring(env, cactus_jni_utf8::utf8_to_utf16(std::string(s)));
}

// On failure (out of memory) GetStringChars leaves an OutOfMemoryError pending and this returns
// "". Callers check env->ExceptionCheck() and return to Java at once, so the error is thrown there.
static std::string jstring_to_utf8(JNIEnv* env, jstring s) {
    if (env->ExceptionCheck()) return std::string();
    jsize len = env->GetStringLength(s);
    const jchar* chars = env->GetStringChars(s, nullptr);
    if (!chars) return std::string();
    std::string out = cactus_jni_utf8::utf16_to_utf8(reinterpret_cast<const char16_t*>(chars), static_cast<size_t>(len));
    env->ReleaseStringChars(s, chars);
    return out;
}

// A jstring argument as standard UTF-8; c_str() is null when the jstring is null. After building
// these, an entry point checks env->ExceptionCheck() and returns if a conversion failed.
class JStringUtf8 {
public:
    JStringUtf8(JNIEnv* env, jstring s) : valid_(s != nullptr) {
        if (s) value_ = jstring_to_utf8(env, s);
    }
    const char* c_str() const { return valid_ ? value_.c_str() : nullptr; }

private:
    bool valid_;
    std::string value_;
};

extern "C" {

static void deliver_token(JNIEnv* env, TokenCallbackContext* ctx, const std::u16string& text, uint32_t token_id) {
    jstring jtoken = new_jstring(env, text);
    if (!jtoken) { env->ExceptionClear(); return; }
    env->CallVoidMethod(ctx->callback, ctx->method, jtoken, static_cast<jint>(token_id));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->DeleteLocalRef(jtoken);
}

// Each token's text is decoded on its own, so a character whose UTF-8 bytes span two tokens
// arrives in two halves. The decoder holds an unfinished tail until the token that completes it;
// that token's callback carries the whole character and the holding token's callback gets "".
static void token_callback_bridge(const char* token, uint32_t token_id, void* user_data) {
    auto* ctx = static_cast<TokenCallbackContext*>(user_data);
    JNIEnv* env = nullptr;
    bool attached = false;
    jint status = ctx->jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (ctx->jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    if (!env) return;
    deliver_token(env, ctx, ctx->decoder.push(token), token_id);
    if (attached) ctx->jvm->DetachCurrentThread();
}

// Called once generation has returned. Only when an unfinished tail is left (the output ended in
// the middle of a character) is there one extra callback, carrying U+FFFD with token id 0: it is
// not a generated token, so callers counting tokens should skip id 0 with an empty or U+FFFD text.
static void finish_token_stream(JNIEnv* env, TokenCallbackContext* ctx) {
    if (!ctx || !ctx->decoder.has_pending()) return;
    deliver_token(env, ctx, ctx->decoder.finish(), 0);
}

static void log_callback_bridge(int level, const char* component, const char* message, void* user_data) {
    auto* ctx = static_cast<LogCallbackContext*>(user_data);
    JNIEnv* env = nullptr;
    bool attached = false;
    jint status = ctx->jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (ctx->jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    if (!env) return;
    jstring jcomponent = new_jstring_utf8(env, component);
    jstring jmessage = new_jstring_utf8(env, message);
    env->CallVoidMethod(ctx->callback, ctx->method, static_cast<jint>(level), jcomponent, jmessage);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    if (jcomponent) env->DeleteLocalRef(jcomponent);
    if (jmessage) env->DeleteLocalRef(jmessage);
    if (attached) ctx->jvm->DetachCurrentThread();
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    return JNI_VERSION_1_6;
}

JNIEXPORT jlong JNICALL
Java_com_cactus_CactusJNI_nativeInit(JNIEnv* env, jobject, jstring modelPath, jstring corpusDir, jboolean cacheIndex) {
    JStringUtf8 pathUtf8(env, modelPath);
    const char* path = pathUtf8.c_str();
    JStringUtf8 corpusUtf8(env, corpusDir);
    const char* corpus = corpusUtf8.c_str();
    if (env->ExceptionCheck()) return 0;
    jlong handle = reinterpret_cast<jlong>(cactus_init(path, corpus, cacheIndex == JNI_TRUE));
    return handle;
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeDestroy(JNIEnv*, jobject, jlong handle) {
    cactus_destroy(reinterpret_cast<cactus_model_t>(handle));
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeReset(JNIEnv*, jobject, jlong handle) {
    cactus_reset(reinterpret_cast<cactus_model_t>(handle));
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeStop(JNIEnv*, jobject, jlong handle) {
    cactus_stop(reinterpret_cast<cactus_model_t>(handle));
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeComplete(JNIEnv* env, jobject, jlong handle,
                                          jstring messagesJson, jbyteArray responseBuffer,
                                          jstring optionsJson, jstring toolsJson,
                                          jobject callback, jbyteArray pcmData) {
    JStringUtf8 messagesUtf8(env, messagesJson);
    const char* messages = messagesUtf8.c_str();
    JStringUtf8 optionsUtf8(env, optionsJson);
    const char* options = optionsUtf8.c_str();
    JStringUtf8 toolsUtf8(env, toolsJson);
    const char* tools = toolsUtf8.c_str();
    if (env->ExceptionCheck()) return -1;

    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    TokenCallbackContext* ctx = nullptr;
    cactus_token_callback cb = nullptr;
    if (callback) {
        JavaVM* jvm = nullptr;
        env->GetJavaVM(&jvm);
        jclass cls = env->GetObjectClass(callback);
        jmethodID method = env->GetMethodID(cls, "onToken", "(Ljava/lang/String;I)V");
        ctx = new TokenCallbackContext{jvm, env->NewGlobalRef(callback), method};
        cb = token_callback_bridge;
    }

    jbyte* pcmBytes = nullptr;
    size_t pcmSize = 0;
    if (pcmData) {
        pcmSize = env->GetArrayLength(pcmData);
        pcmBytes = env->GetByteArrayElements(pcmData, nullptr);
    }

    int result = cactus_complete(
        reinterpret_cast<cactus_model_t>(handle),
        messages, reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize),
        options, tools, cb, ctx,
        reinterpret_cast<const uint8_t*>(pcmBytes), pcmSize
    );

    finish_token_stream(env, ctx);
    if (ctx) { env->DeleteGlobalRef(ctx->callback); delete ctx; }
    env->ReleaseByteArrayElements(responseBuffer, buf, 0);
    if (pcmBytes) env->ReleaseByteArrayElements(pcmData, pcmBytes, JNI_ABORT);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativePrefill(JNIEnv* env, jobject, jlong handle,
                                         jstring messagesJson, jbyteArray responseBuffer,
                                         jstring optionsJson, jstring toolsJson,
                                         jbyteArray pcmData) {
    JStringUtf8 messagesUtf8(env, messagesJson);
    const char* messages = messagesUtf8.c_str();
    JStringUtf8 optionsUtf8(env, optionsJson);
    const char* options = optionsUtf8.c_str();
    JStringUtf8 toolsUtf8(env, toolsJson);
    const char* tools = toolsUtf8.c_str();
    if (env->ExceptionCheck()) return -1;

    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    jbyte* pcmBytes = nullptr;
    size_t pcmSize = 0;
    if (pcmData) {
        pcmSize = env->GetArrayLength(pcmData);
        pcmBytes = env->GetByteArrayElements(pcmData, nullptr);
    }

    int result = cactus_prefill(
        reinterpret_cast<cactus_model_t>(handle),
        messages, reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize),
        options, tools,
        reinterpret_cast<const uint8_t*>(pcmBytes), pcmSize
    );

    env->ReleaseByteArrayElements(responseBuffer, buf, 0);
    if (pcmBytes) env->ReleaseByteArrayElements(pcmData, pcmBytes, JNI_ABORT);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeTokenize(JNIEnv* env, jobject, jlong handle,
                                          jstring text, jintArray tokenBuffer, jlongArray outTokenLen) {
    JStringUtf8 textStrUtf8(env, text);
    const char* textStr = textStrUtf8.c_str();
    if (env->ExceptionCheck()) return -1;
    jsize bufLen = env->GetArrayLength(tokenBuffer);
    jint* tokens = env->GetIntArrayElements(tokenBuffer, nullptr);
    size_t tokenLen = 0;

    int result = cactus_tokenize(
        reinterpret_cast<cactus_model_t>(handle),
        textStr,
        reinterpret_cast<uint32_t*>(tokens),
        static_cast<size_t>(bufLen),
        &tokenLen
    );

    env->ReleaseIntArrayElements(tokenBuffer, tokens, 0);

    jlong len = static_cast<jlong>(tokenLen);
    env->SetLongArrayRegion(outTokenLen, 0, 1, &len);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeScoreWindow(JNIEnv* env, jobject, jlong handle,
                                             jintArray tokens, jlong start, jlong end,
                                             jlong context, jbyteArray responseBuffer) {
    jsize tokenLen = env->GetArrayLength(tokens);
    jint* tokenData = env->GetIntArrayElements(tokens, nullptr);
    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    int result = cactus_score_window(
        reinterpret_cast<cactus_model_t>(handle),
        reinterpret_cast<uint32_t*>(tokenData),
        static_cast<size_t>(tokenLen),
        static_cast<size_t>(start),
        static_cast<size_t>(end),
        static_cast<size_t>(context),
        reinterpret_cast<char*>(buf),
        static_cast<size_t>(bufSize)
    );

    env->ReleaseIntArrayElements(tokens, tokenData, JNI_ABORT);
    env->ReleaseByteArrayElements(responseBuffer, buf, 0);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeTranscribe(JNIEnv* env, jobject, jlong handle,
                                            jstring audioPath, jstring prompt,
                                            jbyteArray responseBuffer,
                                            jstring optionsJson, jobject callback,
                                            jbyteArray pcmData) {
    JStringUtf8 pathUtf8(env, audioPath);
    const char* path = pathUtf8.c_str();
    JStringUtf8 promptStrUtf8(env, prompt);
    const char* promptStr = promptStrUtf8.c_str();
    JStringUtf8 optionsUtf8(env, optionsJson);
    const char* options = optionsUtf8.c_str();
    if (env->ExceptionCheck()) return -1;

    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    TokenCallbackContext* ctx = nullptr;
    cactus_token_callback cb = nullptr;
    if (callback) {
        JavaVM* jvm = nullptr;
        env->GetJavaVM(&jvm);
        jclass cls = env->GetObjectClass(callback);
        jmethodID method = env->GetMethodID(cls, "onToken", "(Ljava/lang/String;I)V");
        ctx = new TokenCallbackContext{jvm, env->NewGlobalRef(callback), method};
        cb = token_callback_bridge;
    }

    jbyte* pcmBytes = nullptr;
    size_t pcmSize = 0;
    if (pcmData) {
        pcmSize = env->GetArrayLength(pcmData);
        pcmBytes = env->GetByteArrayElements(pcmData, nullptr);
    }

    int result = cactus_transcribe(
        reinterpret_cast<cactus_model_t>(handle),
        path, promptStr,
        reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize),
        options, cb, ctx,
        reinterpret_cast<const uint8_t*>(pcmBytes), pcmSize
    );

    finish_token_stream(env, ctx);
    if (ctx) { env->DeleteGlobalRef(ctx->callback); delete ctx; }
    env->ReleaseByteArrayElements(responseBuffer, buf, 0);
    if (pcmBytes) env->ReleaseByteArrayElements(pcmData, pcmBytes, JNI_ABORT);

    return result;
}

JNIEXPORT jlong JNICALL
Java_com_cactus_CactusJNI_nativeStreamTranscribeStart(JNIEnv* env, jobject, jlong handle,
                                                      jstring optionsJson) {
    JStringUtf8 optionsUtf8(env, optionsJson);
    const char* options = optionsUtf8.c_str();
    if (env->ExceptionCheck()) return 0;
    cactus_stream_transcribe_t stream = cactus_stream_transcribe_start(
        reinterpret_cast<cactus_model_t>(handle), options);
    return reinterpret_cast<jlong>(stream);
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeStreamTranscribeProcess(JNIEnv* env, jobject, jlong stream,
                                                        jbyteArray pcmData,
                                                        jbyteArray responseBuffer) {
    jbyte* pcmBytes = pcmData ? env->GetByteArrayElements(pcmData, nullptr) : nullptr;
    size_t pcmSize = pcmData ? static_cast<size_t>(env->GetArrayLength(pcmData)) : 0;

    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    int result = cactus_stream_transcribe_process(
        reinterpret_cast<cactus_stream_transcribe_t>(stream),
        reinterpret_cast<const uint8_t*>(pcmBytes), pcmSize,
        reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize)
    );

    env->ReleaseByteArrayElements(responseBuffer, buf, 0);
    if (pcmBytes) env->ReleaseByteArrayElements(pcmData, pcmBytes, JNI_ABORT);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeStreamTranscribeStop(JNIEnv* env, jobject, jlong stream,
                                                     jbyteArray responseBuffer) {
    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    int result = cactus_stream_transcribe_stop(
        reinterpret_cast<cactus_stream_transcribe_t>(stream),
        reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize)
    );

    env->ReleaseByteArrayElements(responseBuffer, buf, 0);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeEmbed(JNIEnv* env, jobject, jlong handle,
                                       jstring text, jfloatArray embeddingsBuffer,
                                       jlongArray outEmbeddingDim, jboolean normalize) {
    JStringUtf8 textStrUtf8(env, text);
    const char* textStr = textStrUtf8.c_str();
    if (env->ExceptionCheck()) return -1;
    jsize bufSize = env->GetArrayLength(embeddingsBuffer);
    jfloat* buf = env->GetFloatArrayElements(embeddingsBuffer, nullptr);
    size_t embeddingDim = 0;

    int result = cactus_embed(
        reinterpret_cast<cactus_model_t>(handle),
        textStr, buf, static_cast<size_t>(bufSize),
        &embeddingDim, normalize == JNI_TRUE
    );

    env->ReleaseFloatArrayElements(embeddingsBuffer, buf, 0);

    jlong dim = static_cast<jlong>(embeddingDim);
    env->SetLongArrayRegion(outEmbeddingDim, 0, 1, &dim);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeImageEmbed(JNIEnv* env, jobject, jlong handle,
                                            jstring imagePath, jfloatArray embeddingsBuffer,
                                            jlongArray outEmbeddingDim) {
    JStringUtf8 pathUtf8(env, imagePath);
    const char* path = pathUtf8.c_str();
    if (env->ExceptionCheck()) return -1;
    jsize bufSize = env->GetArrayLength(embeddingsBuffer);
    jfloat* buf = env->GetFloatArrayElements(embeddingsBuffer, nullptr);
    size_t embeddingDim = 0;

    int result = cactus_image_embed(
        reinterpret_cast<cactus_model_t>(handle),
        path, buf, static_cast<size_t>(bufSize), &embeddingDim
    );

    env->ReleaseFloatArrayElements(embeddingsBuffer, buf, 0);

    jlong dim = static_cast<jlong>(embeddingDim);
    env->SetLongArrayRegion(outEmbeddingDim, 0, 1, &dim);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeAudioEmbed(JNIEnv* env, jobject, jlong handle,
                                            jstring audioPath, jfloatArray embeddingsBuffer,
                                            jlongArray outEmbeddingDim) {
    JStringUtf8 pathUtf8(env, audioPath);
    const char* path = pathUtf8.c_str();
    if (env->ExceptionCheck()) return -1;
    jsize bufSize = env->GetArrayLength(embeddingsBuffer);
    jfloat* buf = env->GetFloatArrayElements(embeddingsBuffer, nullptr);
    size_t embeddingDim = 0;

    int result = cactus_audio_embed(
        reinterpret_cast<cactus_model_t>(handle),
        path, buf, static_cast<size_t>(bufSize), &embeddingDim
    );

    env->ReleaseFloatArrayElements(embeddingsBuffer, buf, 0);

    jlong dim = static_cast<jlong>(embeddingDim);
    env->SetLongArrayRegion(outEmbeddingDim, 0, 1, &dim);

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeRagQuery(JNIEnv* env, jobject, jlong handle,
                                          jstring query, jbyteArray responseBuffer, jlong topK) {
    JStringUtf8 queryStrUtf8(env, query);
    const char* queryStr = queryStrUtf8.c_str();
    if (env->ExceptionCheck()) return -1;
    jsize bufSize = env->GetArrayLength(responseBuffer);
    jbyte* buf = env->GetByteArrayElements(responseBuffer, nullptr);

    int result = cactus_rag_query(
        reinterpret_cast<cactus_model_t>(handle),
        queryStr, reinterpret_cast<char*>(buf), static_cast<size_t>(bufSize),
        static_cast<size_t>(topK)
    );

    env->ReleaseByteArrayElements(responseBuffer, buf, 0);

    return result;
}

JNIEXPORT jlong JNICALL
Java_com_cactus_CactusJNI_nativeIndexInit(JNIEnv* env, jobject, jstring indexDir, jlong embeddingDim) {
    JStringUtf8 dirUtf8(env, indexDir);
    const char* dir = dirUtf8.c_str();
    if (env->ExceptionCheck()) return 0;
    jlong handle = reinterpret_cast<jlong>(cactus_index_init(dir, static_cast<size_t>(embeddingDim)));
    return handle;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeIndexAdd(JNIEnv* env, jobject, jlong handle,
                                          jintArray ids, jobjectArray documents,
                                          jobjectArray metadatas, jobjectArray embeddings,
                                          jlong embeddingDim) {
    jsize count = env->GetArrayLength(ids);
    jint* idData = env->GetIntArrayElements(ids, nullptr);

    const char** docPtrs = new const char*[count];
    const char** metaPtrs = new const char*[count];
    const float** embPtrs = new const float*[count];
    jstring* docStrings = new jstring[count];
    jstring* metaStrings = new jstring[count];
    jfloatArray* embArrays = new jfloatArray[count];
    std::vector<std::string> docUtf8(count);
    std::vector<std::string> metaUtf8(count);

    jsize acquired = 0;
    for (jsize i = 0; i < count; i++) {
        docStrings[i] = static_cast<jstring>(env->GetObjectArrayElement(documents, i));
        if (!docStrings[i]) break;
        docUtf8[i] = jstring_to_utf8(env, docStrings[i]);
        docPtrs[i] = docUtf8[i].c_str();
        if (env->ExceptionCheck()) { env->DeleteLocalRef(docStrings[i]); break; }

        if (metadatas) {
            metaStrings[i] = static_cast<jstring>(env->GetObjectArrayElement(metadatas, i));
            if (!metaStrings[i]) { env->DeleteLocalRef(docStrings[i]); break; }
            metaUtf8[i] = jstring_to_utf8(env, metaStrings[i]);
            metaPtrs[i] = metaUtf8[i].c_str();
            if (env->ExceptionCheck()) { env->DeleteLocalRef(docStrings[i]); env->DeleteLocalRef(metaStrings[i]); break; }
        } else {
            metaStrings[i] = nullptr;
            metaPtrs[i] = nullptr;
        }

        embArrays[i] = static_cast<jfloatArray>(env->GetObjectArrayElement(embeddings, i));
        if (!embArrays[i]) {
            env->DeleteLocalRef(docStrings[i]);
            if (metaStrings[i]) env->DeleteLocalRef(metaStrings[i]);
            break;
        }
        embPtrs[i] = env->GetFloatArrayElements(embArrays[i], nullptr);
        acquired = i + 1;
    }

    int result;
    if (acquired < count) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        result = -1;
    } else {
        result = cactus_index_add(
            reinterpret_cast<cactus_index_t>(handle),
            reinterpret_cast<const int*>(idData),
            docPtrs, metadatas ? metaPtrs : nullptr, embPtrs,
            static_cast<size_t>(count), static_cast<size_t>(embeddingDim)
        );
    }

    for (jsize i = 0; i < acquired; i++) {
        env->DeleteLocalRef(docStrings[i]);
        if (metaStrings[i]) env->DeleteLocalRef(metaStrings[i]);
        env->ReleaseFloatArrayElements(embArrays[i], const_cast<jfloat*>(embPtrs[i]), JNI_ABORT);
        env->DeleteLocalRef(embArrays[i]);
    }

    env->ReleaseIntArrayElements(ids, idData, JNI_ABORT);
    delete[] docPtrs;
    delete[] metaPtrs;
    delete[] embPtrs;
    delete[] docStrings;
    delete[] metaStrings;
    delete[] embArrays;

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeIndexDelete(JNIEnv* env, jobject, jlong handle, jintArray ids) {
    jsize count = env->GetArrayLength(ids);
    jint* idData = env->GetIntArrayElements(ids, nullptr);

    int result = cactus_index_delete(
        reinterpret_cast<cactus_index_t>(handle),
        reinterpret_cast<const int*>(idData),
        static_cast<size_t>(count)
    );

    env->ReleaseIntArrayElements(ids, idData, JNI_ABORT);
    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeIndexGet(JNIEnv* env, jobject, jlong handle,
                                          jintArray ids,
                                          jobjectArray documentBuffers, jlongArray documentBufferSizes,
                                          jobjectArray metadataBuffers, jlongArray metadataBufferSizes,
                                          jobjectArray embeddingBuffers, jlongArray embeddingBufferSizes) {
    jsize count = env->GetArrayLength(ids);
    jint* idData = env->GetIntArrayElements(ids, nullptr);

    char** docBufs = new char*[count];
    size_t* docSizes = new size_t[count];
    char** metaBufs = new char*[count];
    size_t* metaSizes = new size_t[count];
    float** embBufs = new float*[count];
    size_t* embSizes = new size_t[count];

    jbyteArray* docArrays = new jbyteArray[count];
    jbyteArray* metaArrays = new jbyteArray[count];
    jfloatArray* embArrays = new jfloatArray[count];

    jlong* docSizesIn = env->GetLongArrayElements(documentBufferSizes, nullptr);
    jlong* metaSizesIn = env->GetLongArrayElements(metadataBufferSizes, nullptr);
    jlong* embSizesIn = env->GetLongArrayElements(embeddingBufferSizes, nullptr);

    jsize acquired = 0;
    for (jsize i = 0; i < count; i++) {
        docArrays[i] = static_cast<jbyteArray>(env->GetObjectArrayElement(documentBuffers, i));
        if (!docArrays[i]) break;
        docBufs[i] = reinterpret_cast<char*>(env->GetByteArrayElements(docArrays[i], nullptr));
        docSizes[i] = static_cast<size_t>(docSizesIn[i]);

        metaArrays[i] = static_cast<jbyteArray>(env->GetObjectArrayElement(metadataBuffers, i));
        if (!metaArrays[i]) {
            env->ReleaseByteArrayElements(docArrays[i], reinterpret_cast<jbyte*>(docBufs[i]), JNI_ABORT); env->DeleteLocalRef(docArrays[i]);
            break;
        }
        metaBufs[i] = reinterpret_cast<char*>(env->GetByteArrayElements(metaArrays[i], nullptr));
        metaSizes[i] = static_cast<size_t>(metaSizesIn[i]);

        embArrays[i] = static_cast<jfloatArray>(env->GetObjectArrayElement(embeddingBuffers, i));
        if (!embArrays[i]) {
            env->ReleaseByteArrayElements(docArrays[i], reinterpret_cast<jbyte*>(docBufs[i]), JNI_ABORT); env->DeleteLocalRef(docArrays[i]);
            env->ReleaseByteArrayElements(metaArrays[i], reinterpret_cast<jbyte*>(metaBufs[i]), JNI_ABORT); env->DeleteLocalRef(metaArrays[i]);
            break;
        }
        embBufs[i] = env->GetFloatArrayElements(embArrays[i], nullptr);
        embSizes[i] = static_cast<size_t>(embSizesIn[i]);
        acquired = i + 1;
    }

    int result;
    if (acquired < count) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        result = -1;
    } else {
        result = cactus_index_get(
            reinterpret_cast<cactus_index_t>(handle),
            reinterpret_cast<const int*>(idData),
            static_cast<size_t>(count),
            docBufs, docSizes, metaBufs, metaSizes, embBufs, embSizes
        );
    }

    for (jsize i = 0; i < acquired; i++) {
        env->ReleaseByteArrayElements(docArrays[i], reinterpret_cast<jbyte*>(docBufs[i]), 0);
        env->DeleteLocalRef(docArrays[i]);
        env->ReleaseByteArrayElements(metaArrays[i], reinterpret_cast<jbyte*>(metaBufs[i]), 0);
        env->DeleteLocalRef(metaArrays[i]);
        env->ReleaseFloatArrayElements(embArrays[i], embBufs[i], 0);
        env->DeleteLocalRef(embArrays[i]);
        docSizesIn[i] = static_cast<jlong>(docSizes[i]);
        metaSizesIn[i] = static_cast<jlong>(metaSizes[i]);
        embSizesIn[i] = static_cast<jlong>(embSizes[i]);
    }

    env->ReleaseLongArrayElements(documentBufferSizes, docSizesIn, 0);
    env->ReleaseLongArrayElements(metadataBufferSizes, metaSizesIn, 0);
    env->ReleaseLongArrayElements(embeddingBufferSizes, embSizesIn, 0);
    env->ReleaseIntArrayElements(ids, idData, JNI_ABORT);

    delete[] docBufs;
    delete[] docSizes;
    delete[] metaBufs;
    delete[] metaSizes;
    delete[] embBufs;
    delete[] embSizes;
    delete[] docArrays;
    delete[] metaArrays;
    delete[] embArrays;

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeIndexQuery(JNIEnv* env, jobject, jlong handle,
                                            jobjectArray embeddings, jlong embeddingDim,
                                            jstring optionsJson,
                                            jobjectArray idBuffers, jlongArray idBufferSizes,
                                            jobjectArray scoreBuffers, jlongArray scoreBufferSizes) {
    jsize embCount = env->GetArrayLength(embeddings);
    JStringUtf8 optionsUtf8(env, optionsJson);
    const char* options = optionsUtf8.c_str();
    if (env->ExceptionCheck()) return -1;

    const float** embPtrs = new const float*[embCount];
    jfloatArray* embArrays = new jfloatArray[embCount];

    int** idPtrs = new int*[embCount];
    size_t* idSizes = new size_t[embCount];
    float** scorePtrs = new float*[embCount];
    size_t* scoreSizes = new size_t[embCount];

    jintArray* idJArrays = new jintArray[embCount];
    jfloatArray* scoreJArrays = new jfloatArray[embCount];

    jlong* idSizesIn = env->GetLongArrayElements(idBufferSizes, nullptr);
    jlong* scoreSizesIn = env->GetLongArrayElements(scoreBufferSizes, nullptr);

    jsize acquired = 0;
    for (jsize i = 0; i < embCount; i++) {
        embArrays[i] = static_cast<jfloatArray>(env->GetObjectArrayElement(embeddings, i));
        if (!embArrays[i]) break;
        embPtrs[i] = env->GetFloatArrayElements(embArrays[i], nullptr);

        idJArrays[i] = static_cast<jintArray>(env->GetObjectArrayElement(idBuffers, i));
        if (!idJArrays[i]) {
            env->ReleaseFloatArrayElements(embArrays[i], const_cast<jfloat*>(embPtrs[i]), JNI_ABORT); env->DeleteLocalRef(embArrays[i]);
            break;
        }
        idPtrs[i] = env->GetIntArrayElements(idJArrays[i], nullptr);
        idSizes[i] = static_cast<size_t>(idSizesIn[i]);

        scoreJArrays[i] = static_cast<jfloatArray>(env->GetObjectArrayElement(scoreBuffers, i));
        if (!scoreJArrays[i]) {
            env->ReleaseFloatArrayElements(embArrays[i], const_cast<jfloat*>(embPtrs[i]), JNI_ABORT); env->DeleteLocalRef(embArrays[i]);
            env->ReleaseIntArrayElements(idJArrays[i], idPtrs[i], JNI_ABORT); env->DeleteLocalRef(idJArrays[i]);
            break;
        }
        scorePtrs[i] = env->GetFloatArrayElements(scoreJArrays[i], nullptr);
        scoreSizes[i] = static_cast<size_t>(scoreSizesIn[i]);
        acquired = i + 1;
    }

    int result;
    if (acquired < embCount) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        result = -1;
    } else {
        result = cactus_index_query(
            reinterpret_cast<cactus_index_t>(handle),
            embPtrs, static_cast<size_t>(embCount), static_cast<size_t>(embeddingDim),
            options, idPtrs, idSizes, scorePtrs, scoreSizes
        );
    }

    for (jsize i = 0; i < acquired; i++) {
        env->ReleaseFloatArrayElements(embArrays[i], const_cast<jfloat*>(embPtrs[i]), JNI_ABORT);
        env->DeleteLocalRef(embArrays[i]);
        env->ReleaseIntArrayElements(idJArrays[i], idPtrs[i], 0);
        env->DeleteLocalRef(idJArrays[i]);
        env->ReleaseFloatArrayElements(scoreJArrays[i], scorePtrs[i], 0);
        env->DeleteLocalRef(scoreJArrays[i]);
        idSizesIn[i] = static_cast<jlong>(idSizes[i]);
        scoreSizesIn[i] = static_cast<jlong>(scoreSizes[i]);
    }

    env->ReleaseLongArrayElements(idBufferSizes, idSizesIn, 0);
    env->ReleaseLongArrayElements(scoreBufferSizes, scoreSizesIn, 0);

    delete[] embPtrs;
    delete[] embArrays;
    delete[] idPtrs;
    delete[] idSizes;
    delete[] scorePtrs;
    delete[] scoreSizes;
    delete[] idJArrays;
    delete[] scoreJArrays;

    return result;
}

JNIEXPORT jint JNICALL
Java_com_cactus_CactusJNI_nativeIndexCompact(JNIEnv*, jobject, jlong handle) {
    return cactus_index_compact(reinterpret_cast<cactus_index_t>(handle));
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeIndexDestroy(JNIEnv*, jobject, jlong handle) {
    cactus_index_destroy(reinterpret_cast<cactus_index_t>(handle));
}

JNIEXPORT jstring JNICALL
Java_com_cactus_CactusJNI_nativeGetLastError(JNIEnv* env, jobject) {
    return new_jstring_utf8(env, cactus_get_last_error());
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeLogSetLevel(JNIEnv*, jobject, jint level) {
    cactus_log_set_level(static_cast<int>(level));
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeLogSetCallback(JNIEnv* env, jobject, jobject callback) {
    if (g_log_callback_ctx) {
        env->DeleteGlobalRef(g_log_callback_ctx->callback);
        delete g_log_callback_ctx;
        g_log_callback_ctx = nullptr;
    }
    if (!callback) {
        cactus_log_set_callback(nullptr, nullptr);
        return;
    }
    JavaVM* jvm = nullptr;
    env->GetJavaVM(&jvm);
    jclass cls = env->GetObjectClass(callback);
    jmethodID method = env->GetMethodID(cls, "onLog", "(ILjava/lang/String;Ljava/lang/String;)V");
    if (!method) {
        env->ExceptionClear();
        cactus_log_set_callback(nullptr, nullptr);
        return;
    }
    g_log_callback_ctx = new LogCallbackContext{jvm, env->NewGlobalRef(callback), method};
    cactus_log_set_callback(log_callback_bridge, g_log_callback_ctx);
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeSetTelemetryEnvironment(JNIEnv* env, jobject,
                                                          jstring framework, jstring cacheLocation, jstring version) {
    JStringUtf8 fwUtf8(env, framework);
    const char* fw = fwUtf8.c_str();
    JStringUtf8 cacheUtf8(env, cacheLocation);
    const char* cache = cacheUtf8.c_str();
    JStringUtf8 verUtf8(env, version);
    const char* ver = verUtf8.c_str();
    if (env->ExceptionCheck()) return;
    cactus_set_telemetry_environment(fw, cache, ver);
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeSetAppId(JNIEnv* env, jobject, jstring appId) {
    if (!appId) {
        cactus_set_app_id(nullptr);
        return;
    }
    JStringUtf8 idUtf8(env, appId);
    const char* id = idUtf8.c_str();
    if (env->ExceptionCheck()) return;
    cactus_set_app_id(id);
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeTelemetryFlush(JNIEnv*, jobject) {
    cactus_telemetry_flush();
}

JNIEXPORT void JNICALL
Java_com_cactus_CactusJNI_nativeTelemetryShutdown(JNIEnv*, jobject) {
    cactus_telemetry_shutdown();
}

}
