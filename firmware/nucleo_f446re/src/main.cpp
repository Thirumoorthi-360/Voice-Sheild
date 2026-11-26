// main.cpp - VoiceShield port for the Nucleo-F446RE (Cortex-M4F, 168 MHz, bare-metal CMSIS).
// Implements firmware/common/vs_port.h; the application loop is firmware/common/vs_app.cpp.
//
// Builds (platformio.ini):
//   mic     A0 (PA0): analog electret-mic module biased at Vcc/2 (e.g. MAX9814, MAX4466).
//           TIM2 triggers ADC1 at 8 kHz; DMA2 Stream0 fills a 160-sample ring (two 10 ms
//           halves). The half/full-transfer interrupt only marks which half is ready.
//   replay  No microphone: hops come from a clip in flash (src/replay_audio.h), paced by TIM2
//           at 100 Hz. Measures cycles on speech (T33). Loops the clip as a new call each time.
//
// Outputs: LD2 (PA5) state; PA6 (D12) drives a vibration motor / buzzer through a transistor;
// USART2 TX (PA2) to the ST-LINK virtual COM port at 460800 baud. Cycles: DWT->CYCCNT.
// Each DMA half is overwritten 10 ms later, so no speech is kept.
#include <stdint.h>

#include "stm32f4xx.h"
#include "voiceshield_rt.h"
#include "vs_app.h"
#include "vs_port.h"

#ifdef VS_REPLAY
#if __has_include("replay_audio.h")
#include "replay_audio.h"
#else
#error "Replay build: run  python tools/wav_to_header.py <call.wav>  first"
#endif
#endif

namespace {

constexpr uint32_t kSysClk  = 168000000u;
constexpr uint32_t kApb1Clk = 42000000u;            // APB1 timers run at 2 x 42 = 84 MHz
constexpr uint32_t kTimClk  = 2u * kApb1Clk;
constexpr uint32_t kBaud    = 460800u;
constexpr uint32_t kLedPin  = 5;                    // PA5, LD2
constexpr uint32_t kVibePin = 6;                    // PA6, D12

volatile int8_t   g_ready = -1;                     // half ready for processing, -1 = none
volatile uint32_t g_overruns = 0;
#ifdef VS_REPLAY
uint32_t g_pos = 0;
#else
uint16_t g_adc[2 * VS_HOP];                         // DMA ring: two 10 ms halves
int16_t  g_pcm[VS_HOP];
int32_t  g_dc = 2048 << 8;                          // mic DC level, Q8 of 12-bit counts
#endif

inline void markReady(int8_t half) {
    if (g_ready >= 0) g_overruns = g_overruns + 1;  // the previous hop was not taken in time
    g_ready = half;
}

void clockInit() {
    // HSI 16 MHz -> PLL: M = 8 (2 MHz), N = 168 (336 MHz VCO), P = 2 (168 MHz), Q = 7 (48 MHz)
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    PWR->CR |= PWR_CR_VOS;                            // voltage scale 1
    FLASH->ACR = FLASH_ACR_LATENCY_5WS | FLASH_ACR_PRFTEN | FLASH_ACR_ICEN | FLASH_ACR_DCEN;
    RCC->PLLCFGR = (8u << RCC_PLLCFGR_PLLM_Pos) | (168u << RCC_PLLCFGR_PLLN_Pos) |
                   (0u << RCC_PLLCFGR_PLLP_Pos) | RCC_PLLCFGR_PLLSRC_HSI | (7u << RCC_PLLCFGR_PLLQ_Pos)
#ifdef RCC_PLLCFGR_PLLR_Pos
                   | (2u << RCC_PLLCFGR_PLLR_Pos)
#endif
        ;
    RCC->CR |= RCC_CR_PLLON;
    while (!(RCC->CR & RCC_CR_PLLRDY)) {}
    RCC->CFGR = RCC_CFGR_HPRE_DIV1 | RCC_CFGR_PPRE1_DIV4 | RCC_CFGR_PPRE2_DIV2;
    RCC->CFGR |= RCC_CFGR_SW_PLL;
    while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {}
    SystemCoreClockUpdate();
}

}  // namespace

// ---------------------------------------------------------------- port layer
void port_init(void) {
    SCB->CPACR |= (0xFu << 20);                       // FPU on (SystemInit normally does this too)
    __DSB();
    __ISB();
    clockInit();

    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;              // LED, vibration, USART2 TX
    GPIOA->MODER &= ~((3u << (kLedPin * 2)) | (3u << (kVibePin * 2)) | (3u << (2 * 2)));
    GPIOA->MODER |= (1u << (kLedPin * 2)) | (1u << (kVibePin * 2)) | (2u << (2 * 2));
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(0xFu << (2 * 4))) | (7u << (2 * 4));
    GPIOA->BSRR = (1u << (kLedPin + 16)) | (1u << (kVibePin + 16));

    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;
    USART2->BRR = (kApb1Clk + kBaud / 2u) / kBaud;
    USART2->CR1 = USART_CR1_UE | USART_CR1_TE;

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;   // DWT cycle counter
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    DBGMCU->CR |= DBGMCU_CR_DBG_SLEEP;               // keep the debugger working during WFI
}

#ifndef VS_REPLAY
void port_audio_start(void) {
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    GPIOA->MODER |= 3u << (0 * 2);                    // PA0 analog

    ADC->CCR = (ADC->CCR & ~ADC_CCR_ADCPRE) | ADC_CCR_ADCPRE_0;   // ADC clock 84 / 4 = 21 MHz
    ADC1->CR1 = 0;                                    // 12-bit, one channel
    ADC1->SMPR2 = 4u << ADC_SMPR2_SMP0_Pos;           // 84-cycle sample time on channel 0
    ADC1->SQR1 = 0;
    ADC1->SQR3 = 0;                                   // channel 0 (PA0)
    ADC1->CR2 = ADC_CR2_DMA | ADC_CR2_DDS | (6u << ADC_CR2_EXTSEL_Pos) | ADC_CR2_EXTEN_0 | ADC_CR2_ADON;
                                                      // trigger: TIM2 TRGO, rising edge
    DMA2_Stream0->CR = 0;                             // stream 0, channel 0 = ADC1
    while (DMA2_Stream0->CR & DMA_SxCR_EN) {}
    DMA2->LIFCR = 0x3Du;                              // clear all stream 0 flags
    DMA2_Stream0->PAR = reinterpret_cast<uint32_t>(&ADC1->DR);
    DMA2_Stream0->M0AR = reinterpret_cast<uint32_t>(g_adc);
    DMA2_Stream0->NDTR = 2u * VS_HOP;
    DMA2_Stream0->CR = DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC | DMA_SxCR_CIRC |
                       DMA_SxCR_HTIE | DMA_SxCR_TCIE | DMA_SxCR_PL_1;
    DMA2_Stream0->CR |= DMA_SxCR_EN;
    NVIC_SetPriority(DMA2_Stream0_IRQn, 1);
    NVIC_EnableIRQ(DMA2_Stream0_IRQn);

    TIM2->PSC = 0;
    TIM2->ARR = kTimClk / VS_FS - 1u;                 // 84 MHz / 10500 = 8 kHz
    TIM2->CR2 = 2u << TIM_CR2_MMS_Pos;                // TRGO on update
    TIM2->CR1 = TIM_CR1_CEN;
}
#else
void port_audio_start(void) {                         // 100 Hz tick paces the replayed hops
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    TIM2->PSC = kTimClk / 10000u - 1u;                // 10 kHz
    TIM2->ARR = 100u - 1u;                            // 100 Hz
    TIM2->DIER = TIM_DIER_UIE;
    NVIC_SetPriority(TIM2_IRQn, 1);
    NVIC_EnableIRQ(TIM2_IRQn);
    TIM2->CR1 = TIM_CR1_CEN;
}
#endif

const int16_t* port_wait_hop(void) {
    while (g_ready < 0) __WFI();                      // sleep between hops
    __disable_irq();
    const int8_t half = g_ready;
    g_ready = -1;
    __enable_irq();
#ifdef VS_REPLAY
    (void)half;
    if (g_pos + VS_HOP > kReplayLen) return nullptr;  // end of the clip
    const int16_t* p = &kReplay[g_pos];
    g_pos += VS_HOP;
    return p;
#else
    const uint16_t* src = &g_adc[half * VS_HOP];
    for (int i = 0; i < VS_HOP; ++i) {                // remove the mic bias, 12 -> 16 bit
        const int32_t x = static_cast<int32_t>(src[i]) << 8;
        g_dc += (x - g_dc) >> 10;                     // ~1 Hz tracking at 8 kHz
        int32_t y = (x - g_dc) >> 4;
        if (y > 32767) y = 32767;
        if (y < -32768) y = -32768;
        g_pcm[i] = static_cast<int16_t>(y);
    }
    return g_pcm;
#endif
}

int port_restart(void) {
#ifdef VS_REPLAY
    g_pos = 0;                                        // replay the clip as a new call
#endif
    return 1;
}

uint32_t port_cycles(void) { return DWT->CYCCNT; }
uint32_t port_cycles_per_hop(void) { return SystemCoreClock / 100u; }
uint32_t port_overruns(void) { return g_overruns; }
void port_led(int on) { GPIOA->BSRR = on ? (1u << kLedPin) : (1u << (kLedPin + 16)); }
void port_vibe(int on) { GPIOA->BSRR = on ? (1u << kVibePin) : (1u << (kVibePin + 16)); }

void port_puts(const char* s) {
    while (*s) {
        while (!(USART2->SR & USART_SR_TXE)) {}
        USART2->DR = static_cast<uint8_t>(*s++);
    }
}

// ---------------------------------------------------------------- interrupts and entry point
extern "C" void DMA2_Stream0_IRQHandler() {
    const uint32_t isr = DMA2->LISR;
    if (isr & DMA_LISR_HTIF0) { DMA2->LIFCR = DMA_LIFCR_CHTIF0; markReady(0); }
    if (isr & DMA_LISR_TCIF0) { DMA2->LIFCR = DMA_LIFCR_CTCIF0; markReady(1); }
    DMA2->LIFCR = DMA_LIFCR_CTEIF0 | DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;
}

extern "C" void TIM2_IRQHandler() {
    static int8_t half = 0;
    if (TIM2->SR & TIM_SR_UIF) {
        TIM2->SR = ~TIM_SR_UIF;
        markReady(half);
        half ^= 1;
    }
}

int main() {
#ifdef VS_REPLAY
    return vs_app_run("VoiceShield on Nucleo-F446RE, 168 MHz, replay build");
#else
    return vs_app_run("VoiceShield on Nucleo-F446RE, 168 MHz, microphone on A0");
#endif
}
