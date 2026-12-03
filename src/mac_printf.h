#ifndef MACLOAD_MAC_PRINTF_H
#define MACLOAD_MAC_PRINTF_H

#include <stdint.h>
#include <stddef.h>

/* va_list в System V ABI (x86_64). На macOS va_list — массив из одной такой структуры. */
typedef struct {
    uint32_t gp_offset;          /* 0..48: следующий GPR в reg_save_area  */
    uint32_t fp_offset;          /* 48..176: следующий XMM                */
    uint8_t *overflow_arg_area;  /* аргументы, не влезшие в регистры      */
    uint8_t *reg_save_area;
} sysv_va;

/* Возвращает malloc-строку с результатом. */
char *mac_vformat(const char *fmt, sysv_va *ap, size_t *out_len);
int   mac_vsscanf(const char *str, const char *fmt, sysv_va *ap);

#endif
