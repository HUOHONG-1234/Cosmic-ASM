#ifndef COSMIC_BOOT_H
#define COSMIC_BOOT_H

/* v12 Tabby Cat: 进程内启动计时（COSMIC_BOOT_TRACE=1 或 --boot-trace 时生效）。
 * 只记录少数几个阶段的时间戳，退出前用 boot_trace_dump 打到 stderr：
 *   [boot] cosmic: entry=0.000ms compiled=0.120ms loaded=0.190ms run=0.200ms done=0.420ms
 */

#include <stdint.h>

void boot_trace_force_enable(void);
int boot_trace_enabled(void);
void boot_trace_reset(void);
void boot_trace_mark(const char *stage);
void boot_trace_dump(const char *who);
uint64_t boot_trace_now_ns(void);

#endif
