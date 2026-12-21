/* v12 Tabby Cat: 访问构建期内嵌的 cosmicrt 运行时镜像。 */
#include "rt_payload.h"

#ifdef COSMIC_HAS_RT_BLOB
#include "rt_payload.inc"

const unsigned char *cosmic_rt_image(size_t *size) {
    if (size) *size = payload_cosmicrt_size;
    return payload_cosmicrt;
}
#else
const unsigned char *cosmic_rt_image(size_t *size) {
    if (size) *size = 0;
    return NULL;
}
#endif
