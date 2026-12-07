/* The audio coprocessor firmware (src/coproc), built by the app Makefile
 * and embedded here; the platform loads it into the coprocessor's RAM. */
#include <stddef.h>
#include <stdint.h>

#ifndef P8P_COPROC_BIN
#error "P8P_COPROC_BIN must name the built coproc.bin"
#endif

__asm__(".section .rodata\n"
        ".balign 4\n"
        ".global p8p_coproc_firmware\n"
        "p8p_coproc_firmware:\n"
        ".incbin \"" P8P_COPROC_BIN "\"\n"
        ".global p8p_coproc_firmware_end\n"
        "p8p_coproc_firmware_end:\n"
        ".previous\n");

extern const uint8_t p8p_coproc_firmware[], p8p_coproc_firmware_end[];

const uint8_t *p8p_coproc_firmware_data(size_t *size) {
    *size = (size_t)(p8p_coproc_firmware_end - p8p_coproc_firmware);
    return p8p_coproc_firmware;
}
