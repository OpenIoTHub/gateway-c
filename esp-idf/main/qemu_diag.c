/*
 * 仅 QEMU 构建的诊断钩子。
 *
 * 8MiB 回显有时会在传输开始后不再调度任何任务（优先级 24 的心跳也停）。
 * 最后一次心跳看到的中断阈值仍是正常值 1。这和「临界区把阈值设成 4 之后没能恢复」
 * 一致：阈值 >= 4 会挡住优先级 1 的系统节拍和以太网中断，emac_rx 卡在
 * vPortYield 里等一个进不来的让出中断。QEMU 启动参数关掉了中断看门狗，所以不会重启。
 *
 * 节拍一旦停掉，普通任务就没法再把阈值改回来。曾试过把定时器中断抬到优先级 4，
 * 在 rtos_int_exit 返回前改阈值：那个函数会换成任务栈，用 C 包装会跳到非法地址；
 * 定时器服务例程本身也不是按优先级 4 写的，抬上去之后固件会立刻软件复位。
 * 因此这里只保留 tick 钩子，用来抓住「节拍中断穿透了临界区」的情况。
 *
 * 钩子读的是 RISC-V 移植层的临界区计数、中断阈值寄存器和 mepc。Xtensa 的芯片
 * （esp32、esp32s3，双核）没有这几样东西，那边的 QEMU 构建不挂钩子。
 */
#include "sdkconfig.h"
#if CONFIG_OIH_APP_NET_OPENETH && CONFIG_IDF_TARGET_ARCH_RISCV
#include "esp_freertos_hooks.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "soc/interrupt_reg.h"
#include "soc/soc.h"

extern volatile UBaseType_t port_uxCriticalNesting[];
extern volatile UBaseType_t port_uxOldInterruptState[];
static volatile unsigned s_hits;

static void IRAM_ATTR tick_hook(void)
{
    if (port_uxCriticalNesting[0] != 0) {
        if (s_hits++ < 5) {
            esp_rom_printf("DIAG: tick ISR inside critical section: nesting=%u old=%u thresh=%u mepc=0x%x\n",
                           (unsigned)port_uxCriticalNesting[0], (unsigned)port_uxOldInterruptState[0],
                           (unsigned)REG_READ(INTERRUPT_CORE0_CPU_INT_THRESH_REG), (unsigned)RV_READ_CSR(mepc));
        }
    }
}

void qemu_diag_start(void)
{
    esp_register_freertos_tick_hook(tick_hook);
}
#else
void qemu_diag_start(void)
{
}
#endif
