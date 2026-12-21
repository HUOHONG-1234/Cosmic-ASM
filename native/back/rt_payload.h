#ifndef COSMIC_RT_PAYLOAD_H
#define COSMIC_RT_PAYLOAD_H

#include <stddef.h>

/* 内嵌在编译器里的 cosmicrt 运行时镜像（构建期由 embed_tool 生成）。
 * 非 Windows 构建返回 NULL（AOT 只支持 win-x64）。 */
const unsigned char *cosmic_rt_image(size_t *size);

#endif
