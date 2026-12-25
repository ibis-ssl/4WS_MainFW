/*
 * OFW1 framed UARTを受信し、CRC検証済みimageをinactive slotへ書いてpending起動へ切り替える。
 */
#include "boot_uart_update.h"
#include "boot_update.h"

#include "boot_crc32c.h"
#include "boot_flash.h"
#include "boot_image.h"
#include "stm32g474xx.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define UART_HEADER_SIZE 12U
#define UART_TRAILER_SIZE 4U
#define UART_MAX_PAYLOAD 920U

static uint8_t frame[UART_HEADER_SIZE + UART_MAX_PAYLOAD + UART_TRAILER_SIZE];
static uint8_t response[UART_HEADER_SIZE + 8U + UART_TRAILER_SIZE];
volatile uint32_t boot_uart_rx_count;
volatile uint32_t boot_uart_last_byte;

static uint16_t load_u16(const uint8_t * p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8U); }
static uint32_t load_u32(const uint8_t * p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U); }
static void store_u16(uint8_t * p,uint16_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8U); }
static void store_u32(uint8_t * p,uint32_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8U);p[2]=(uint8_t)(v>>16U);p[3]=(uint8_t)(v>>24U); }

static uint16_t crc16(const uint8_t * data,uint32_t length)
{
  uint16_t crc=UINT16_C(0xFFFF);
  for(uint32_t i=0;i<length;i++){crc^=(uint16_t)data[i]<<8U;for(uint32_t b=0;b<8U;b++)crc=(crc&UINT16_C(0x8000))?(uint16_t)((crc<<1U)^UINT16_C(0x1021)):(uint16_t)(crc<<1U);}
  return crc;
}

static void uart_init(void)
{
  /* J13はPC0 RX、PC1 TX、AF8。リセット直後のPCLK1は16 MHz。 */
  RCC->AHB2ENR |= RCC_AHB2ENR_GPIOCEN;
  RCC->APB1ENR2 |= RCC_APB1ENR2_LPUART1EN;
  (void)RCC->APB1ENR2;
  GPIOC->AFR[0] = (GPIOC->AFR[0] & ~255U) | 0x88U;
  GPIOC->OSPEEDR |= 15U;
  GPIOC->MODER = (GPIOC->MODER & ~15U) | 10U;
  LPUART1->BRR = 4096U;
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  LPUART1->CR1=USART_CR1_TE|USART_CR1_RE|USART_CR1_FIFOEN;
  LPUART1->CR1|=USART_CR1_UE;
}

static void uart_send(const uint8_t * data,uint32_t length)
{
  for(uint32_t i=0;i<length;i++){while((LPUART1->ISR&USART_ISR_TXE_TXFNF)==0U){}LPUART1->TDR=data[i];}
  while((LPUART1->ISR&USART_ISR_TC)==0U){}
}

static uint8_t uart_read(void)
{
  uint32_t start = DWT->CYCCNT;
  while((LPUART1->ISR&USART_ISR_RXNE_RXFNE)==0U){
    if (DWT->CYCCNT - start > 16000000U * 30U) NVIC_SystemReset();
    if((LPUART1->ISR&(USART_ISR_ORE|USART_ISR_FE|USART_ISR_NE))!=0U)LPUART1->ICR=USART_ICR_ORECF|USART_ICR_FECF|USART_ICR_NECF;
  }
  const uint8_t value=(uint8_t)LPUART1->RDR;
  boot_uart_last_byte=value;
  boot_uart_rx_count++;
  return value;
}

static uint16_t receive_frame(uint8_t * type,uint16_t * sequence)
{
  static const uint8_t magic[4]={'O','F','W','1'};
  uint32_t matched=0U;
  while(matched<4U){const uint8_t value=uart_read();if(value==magic[matched])frame[matched++]=value;else matched=value==magic[0]?1U:0U;}
  for(uint32_t i=4U;i<UART_HEADER_SIZE;i++)frame[i]=uart_read();
  const uint16_t length=load_u16(&frame[8]);
  if(frame[4]!=1U||length>UART_MAX_PAYLOAD||crc16(frame,10U)!=load_u16(&frame[10]))return UINT16_MAX;
  for(uint32_t i=0U;i<(uint32_t)length+UART_TRAILER_SIZE;i++)frame[UART_HEADER_SIZE+i]=uart_read();
  if(boot_crc32c(frame,UART_HEADER_SIZE+length)!=load_u32(&frame[UART_HEADER_SIZE+length]))return UINT16_MAX;
  *type=frame[5];*sequence=load_u16(&frame[6]);return length;
}

static void send_result(uint8_t type,uint16_t sequence,uint8_t status,uint8_t slot,uint8_t state,uint8_t flags,uint32_t value)
{
  const uint8_t header[6]={'O','F','W','1',1U,(uint8_t)(type|UINT8_C(0x80))};
  memcpy(response,header,sizeof(header));store_u16(&response[6],sequence);store_u16(&response[8],8U);store_u16(&response[10],crc16(response,10U));
  response[12]=status;response[13]=slot;response[14]=state;response[15]=flags;store_u32(&response[16],value);store_u32(&response[20],boot_crc32c(response,20U));
  uart_send(response,sizeof(response));
}

void boot_uart_update(boot_slot_t running_slot)
{
  boot_update_init(running_slot);
  uart_init();
  for (;;) {
    uint8_t type;
    uint16_t sequence;
    const uint16_t length=receive_frame(&type,&sequence);
    if (length==UINT16_MAX) continue;
    boot_result_t r=boot_update_handle(type,&frame[UART_HEADER_SIZE],length);
    send_result(type,sequence,r.status,r.slot,r.state,r.flags,r.value);
    if (type==MSG_REBOOT) NVIC_SystemReset();
  }
}
