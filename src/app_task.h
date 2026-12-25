#pragma once

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/*
 * Task stacks. xTaskCreate sends any stack larger than
 * CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL to PSRAM. A task that calls NVS or
 * the flash itself (ringer, nvsio, the setup server) has to keep its stack
 * in internal RAM: those calls turn the cache off, and a stack in PSRAM
 * faults. Provisioning keeps its stack in PSRAM and hands NVS writes to
 * nvsio. The TCB stays internal either way. These tasks run until reset,
 * so the stack and TCB are not freed.
 */
static inline BaseType_t app_task_create(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                                        UBaseType_t prio, TaskHandle_t *out, BaseType_t core, uint32_t caps)
{
    /* Xtensa wants the stack pointer 16-byte aligned. */
    StackType_t *stack = heap_caps_aligned_alloc(16, stack_bytes, caps);
    StaticTask_t *tcb = heap_caps_aligned_alloc(16, sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!stack || !tcb) {
        heap_caps_free(stack);
        heap_caps_free(tcb);
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    TaskHandle_t h = xTaskCreateStaticPinnedToCore(fn, name, stack_bytes, arg, prio, stack, tcb, core);
    if (!h) {
        heap_caps_free(stack);
        heap_caps_free(tcb);
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    if (out) {
        *out = h;
    }
    return pdPASS;
}

#define APP_TASK_INTERNAL (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define APP_TASK_PSRAM    (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
