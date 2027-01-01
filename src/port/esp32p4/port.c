#define DMOD_ENABLE_REGISTRATION ON
#include "dmod.h"
#include "dmrng_port.h"
#include <errno.h>
#include <stdint.h>

/*
 * dmrng_port for the ESP32-P4 (rev 3.x): RNG_DATA_REG of the LP TRNG, a 32-bit word of the hardware random generator.
 *
 * The entropy of the generator of revision 3 is the thermal noise of a ring oscillator (BUF_CHAIN) that the TRNG samples, with the SAR
 * ADC as a second source (ESP-IDF: docs "Random Number Generation", bootloader_random_esp32p4.c: trng_ll_enable). The port switches the
 * TRNG on - its clock, a reset, the timer and the sampling - and leaves the SAR ADC out (its setup goes through the analog bus of the
 * chip), as the ESP32-S3 port leaves it out next to the RC oscillator. A word must not be taken faster than the entropy comes in: the
 * port waits WORD_SPACING_US between the words (the 25 us of the ESP32-S3 port), by the cycle counter of the CPU counted for the
 * highest clock of the chip (400 MHz) - at a lower clock the wait is only longer. (The chip has no dmclk port: its clocks are set by
 * dmod-boot.)
 *
 * Only instance 0. There is no ready flag and no error flag: the timeout of the API is not needed, and a word equal to the previous
 * one (probability 2^-32) is a fault, as in the STM32 port.
 */
#define LP_TRNG_BASE                0x50126000UL
#define RNG_CFG_REG                 (*(volatile uint32_t *)(LP_TRNG_BASE + 0x0UL))
#define RNG_DATA_REG                (*(volatile uint32_t *)(LP_TRNG_BASE + 0x4UL))
#define RNG_RSTN_REG                (*(volatile uint32_t *)(LP_TRNG_BASE + 0x8UL))
#define RNG_DATE_REG                (*(volatile uint32_t *)(LP_TRNG_BASE + 0xCUL))
#define RNG_CFG_SAMPLE_ENABLE       (1UL << 0)
#define RNG_CFG_TIMER_EN            (1UL << 9)
#define RNG_RSTN                    (1UL << 0)
#define RNG_DATE_CLK_EN             (1UL << 31)
#define WORD_SPACING_US             25U
#define CPU_MAX_MHZ                 400U

static bool acquired;
static bool have_previous;
static uint32_t previous;
static int fault;
static uint32_t cfg_before;
static uint32_t date_before;

static uint32_t cycles(void)
{
    uint32_t c;
    __asm__ __volatile__("rdcycle %0" : "=r"(c));
    return c;
}

static void delay_us(uint32_t us)
{
    uint32_t start = cycles();
    uint32_t wait = us * CPU_MAX_MHZ;
    while ((uint32_t)(cycles() - start) < wait)
    {
    }
}

dmod_dmrng_port_api_declaration(1.0, int, _acquire, (uint32_t instance))
{
    if (instance != 0)
        return -ENODEV;
    if (acquired)
        return -EBUSY;
    Dmod_EnterCritical();
    cfg_before = RNG_CFG_REG;
    date_before = RNG_DATE_REG;
    RNG_DATE_REG |= RNG_DATE_CLK_EN;
    RNG_RSTN_REG &= ~RNG_RSTN;
    RNG_RSTN_REG |= RNG_RSTN;
    RNG_CFG_REG |= RNG_CFG_TIMER_EN | RNG_CFG_SAMPLE_ENABLE;
    Dmod_ExitCritical();
    have_previous = false;
    previous = 0;
    fault = 0;
    acquired = true;
    return 0;
}

dmod_dmrng_port_api_declaration(1.0, int, _release, (uint32_t instance))
{
    if (instance != 0 || !acquired)
        return -EINVAL;
    Dmod_EnterCritical();
    RNG_CFG_REG = (RNG_CFG_REG & ~(RNG_CFG_TIMER_EN | RNG_CFG_SAMPLE_ENABLE)) |
                  (cfg_before & (RNG_CFG_TIMER_EN | RNG_CFG_SAMPLE_ENABLE));
    RNG_DATE_REG = (RNG_DATE_REG & ~RNG_DATE_CLK_EN) | (date_before & RNG_DATE_CLK_EN);
    Dmod_ExitCritical();
    acquired = false;
    have_previous = false;
    previous = 0;
    return 0;
}

static uint32_t next_word(void)
{
    delay_us(WORD_SPACING_US);
    return RNG_DATA_REG;
}

dmod_dmrng_port_api_declaration(1.0, int, _read_word, (uint32_t instance, uint32_t timeout_ms, uint32_t *word))
{
    if (word == NULL || timeout_ms == 0 || timeout_ms > 1000)
        return -EINVAL;
    *word = 0;
    if (instance != 0 || !acquired)
        return -ENODEV;
    if (fault != 0)
        return fault;
    if (!have_previous)
    {
        previous = next_word();                         /* the first sample is discarded */
        have_previous = true;
    }
    uint32_t value = next_word();
    if (value == previous)
    {
        fault = -EIO;                                   /* fail closed until release + acquire */
        return fault;
    }
    previous = value;
    *word = value;
    return 0;
}

int dmod_init(const Dmod_Config_t *config)
{
    (void)config;
    return 0;
}

int dmod_deinit(void)
{
    return acquired ? -EBUSY : 0;
}
