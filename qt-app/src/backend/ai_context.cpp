#include "ai_context.h"

// 函数内静态：构造线程安全（C++11 magic static），进程内唯一。
AiContext &aiCtx()
{
    static AiContext s;
    return s;
}