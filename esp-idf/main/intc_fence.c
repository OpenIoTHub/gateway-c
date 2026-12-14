/*
 * ESP32-C3 / C2 的 FreeRTOS 临界区：抬高中断阈值之后先 fence 并读回，再打开 MIE。
 *
 * ESP-IDF v5.5.3 的写法（esp_private/interrupt_intc.h 的 rv_utils_set_intlevel_regval）在写阈值之后
 * 马上打开 MIE。新阈值还没生效时，一个优先级 1 的中断可能在临界区里被接走；它的服务例程要是切换了
 * 任务，退出时把进来时的阈值 4 恢复给下一个任务。那个任务不在临界区，却挡住了节拍、让出和网卡中断，
 * 最后在 vPortYield 里空转，中断看门狗复位。见 espressif/esp-idf#19337（IDFGH-18585）：真芯片上
 * 几小时一两次，QEMU 的 esp32c3 上大流量时几秒就出现。上游的修复就是下面这几行，合入的 IDF 版本
 * 带上之后可以删掉这个文件和 CMakeLists.txt 里的 --wrap。
 *
 * 只替换另一个目标文件调过来的入口（--wrap 的规则）。port.c 自己里面 vPortEnterCritical
 * 调 xPortSetInterruptMaskFromISR 不经过这里，所以两个都要换。这些函数在关掉 Flash 缓存时也会被调用，
 * 必须在 IRAM。
 */
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if CONFIG_IDF_TARGET_ARCH_RISCV && !SOC_INT_CLIC_SUPPORTED && !SOC_INT_PLIC_SUPPORTED && \
    CONFIG_FREERTOS_NUMBER_OF_CORES == 1
#include <stdint.h>

#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "riscv/rv_utils.h"
#include "soc/interrupt_reg.h"

extern volatile UBaseType_t port_uxCriticalNesting[];
extern volatile UBaseType_t port_uxOldInterruptState[];

FORCE_INLINE_ATTR uint32_t raise_intlevel(uint32_t level)
{
    uint32_t mstatus = RV_CLEAR_CSR(mstatus, MSTATUS_MIE);
    uint32_t old = REG_READ(INTERRUPT_CURRENT_CORE_INT_THRESH_REG);

    REG_WRITE(INTERRUPT_CURRENT_CORE_INT_THRESH_REG, level);
    asm volatile("fence" ::: "memory");
    (void)REG_READ(INTERRUPT_CURRENT_CORE_INT_THRESH_REG);
    RV_SET_CSR(mstatus, mstatus & MSTATUS_MIE);
    return old;
}

UBaseType_t IRAM_ATTR __wrap_xPortSetInterruptMaskFromISR(void)
{
    return raise_intlevel(RVHAL_EXCM_LEVEL);
}

void IRAM_ATTR __wrap_vPortEnterCritical(void)
{
    UBaseType_t state = raise_intlevel(RVHAL_EXCM_LEVEL);

    port_uxCriticalNesting[0]++;
    if (port_uxCriticalNesting[0] == 1) {
        port_uxOldInterruptState[0] = state;
    }
}
#endif
