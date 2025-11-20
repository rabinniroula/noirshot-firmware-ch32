#include "st7735.h"
#include <debug.h>
#include "usb_host_config.h"

#define TIMER_PERIOD 50000

volatile u8 image_buffer[12800];
volatile u8 image_received = 0;
volatile u8 button_pressed = 0;
volatile int cntPtr = 0;
volatile u8 timeout_occurred = 0;
volatile u8 button_last_state = 1; // For debouncing

#define BACKLIGHT_ON() (GPIOA->BSHR |= 1 << 1) // PA1 HIGH
void USART2_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM1_UP_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void usart2Config();
void nvicConfig();
void sendGimme();
void TIM1_INT_Init(u16 arr, u16 psc);
u8 checkEndMarker();
void initGPIOS();
void printImage();
void resetImageReception();
void showProgressBar();
#define println(fmt, ...) printf(fmt "\r\n", ##__VA_ARGS__)

int main()
{
	NVIC_PriorityGroupConfig(NVIC_PriorityGroup_1);
	SystemCoreClockUpdate();
	Delay_Init();
	USART_Printf_Init(115200);
	printf("SystemClk:%d\r\n", SystemCoreClock);
	printf("ChipID:%08x\r\n", DBGMCU_GetCHIPID());
	printf("USART Interrupt TEST\r\n");
	
	BACKLIGHT_ON();
	tft_init();
	tft_set_background_color(BLACK);
	tft_fill_rect(0, 0, 240, 320, BLACK);
	tft_set_color(WHITE);
	tft_set_cursor(44, 130);
	tft_print("NoirShot");
	showProgressBar();
	tft_fill_rect(0, 0, 240, 320, BLACK);
	tft_set_cursor(84, 124);
	tft_print("Point");
	tft_set_cursor(95, 160);
	tft_print("and");
	tft_set_cursor(80, 196);
	tft_print("Shoot");

	TIM3_Init(9, SystemCoreClock / 10000 - 1);
	USBFS_RCC_Init();
	USBFS_Host_Init(ENABLE);
	memset(&RootHubDev.bStatus, 0, sizeof(ROOT_HUB_DEVICE));
	memset(&HostCtl[DEF_USBFS_PORT_INDEX * DEF_ONE_USB_SUP_DEV_TOTAL].InterfaceNum, 0, DEF_ONE_USB_SUP_DEV_TOTAL * sizeof(HOST_CTL));

	initGPIOS();
	usart2Config();
	TIM1_INT_Init(5000 - 1, 28800 - 1); // Initialize timer but don't start it
	GPIO_WriteBit(GPIOB, GPIO_Pin_14, SET);
	
	while (1)
	{
		// Check PB15 button press with debouncing
		u8 current_button_state = GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_10);
		
		// Detect falling edge (button press)
		if (button_last_state == 1 && current_button_state == 0 && !button_pressed)
		{
			// printf("Button pressed\r\n");
			button_pressed = 1;
			Delay_Ms(200);
			GPIO_SetBits(GPIOA, GPIO_Pin_15);
			Delay_Ms(200);
			GPIO_ResetBits(GPIOA, GPIO_Pin_15);
			Delay_Ms(200);
			GPIO_SetBits(GPIOA, GPIO_Pin_15);
			Delay_Ms(400);
			GPIO_ResetBits(GPIOA, GPIO_Pin_15);
			sendGimme();
		}
		button_last_state = current_button_state;
		
		USBH_MainDeal();
		
		// Check if we're waiting for image data
		if (button_pressed == 1 && !timeout_occurred)
		{
			if (checkEndMarker() == 1)
			{
				printf("Image received successfully\r\n");
				TIM_Cmd(TIM1, DISABLE); // Stop timeout timer
				printImage();
				resetImageReception(); // Reset for next image
				printf("Image processing complete\r\n");
			}
		}
		
		// Check if timeout occurred
		if (timeout_occurred)
		{
			printf("Timeout: Image not received in time\r\n");
			resetImageReception();
		}
		
		Delay_Ms(50); // Reduced delay for better responsiveness
	}
}

void resetImageReception()
{
	button_pressed = 0;
	image_received = 0;
	timeout_occurred = 0;
	cntPtr = 0;
	memset((void*)image_buffer, 0, sizeof(image_buffer));
	TIM_Cmd(TIM1, DISABLE);
}

void printImage()
{
	tft_fill_rect(0, 0, 240, 320, BLACK);
	tft_set_cursor(30, 130);
	tft_print("PRINTING");
	
	// Assume printer is at HostCtl[RootHubDev.DeviceIndex].Interface[0]
	uint8_t index = RootHubDev.DeviceIndex;
	uint8_t intf = 0; // Use first interface
	uint8_t endp = HostCtl[index].Interface[intf].OutEndpAddr[0];
	uint8_t *pendp_tog = &HostCtl[index].Interface[intf].OutEndpTog[0];
	uint16_t max_pkt = HostCtl[index].Interface[intf].OutEndpSize[0];

	printf("max_pkt: %d\n", max_pkt);
	if (max_pkt == 0) {
		printf("Error: max_pkt is zero, cannot send data\n");
		return;
	}
	
	uint16_t sent = 0;
	uint8_t status = 0;
	
	// Send image data excluding the end marker
	uint16_t data_length = cntPtr - 13; // Subtract end marker length

	while (sent < data_length) {
		uint16_t chunk = (data_length - sent > max_pkt) ? max_pkt : (data_length - sent);
		status = USBFSH_SendEndpData(endp, pendp_tog, (uint8_t *)&image_buffer[sent], chunk);
		if (status != ERR_SUCCESS) {
			printf("Print error: %02x\r\n", status);
			break;
		}
		printf("sent: %d bytes, status: %d\r\n", sent, status);
		sent += chunk;
	}
	printf("Print done, sent %d bytes\r\n", sent);
	
	Delay_Ms(500);
	
	tft_fill_rect(0, 0, 240, 320, BLACK);
	tft_set_cursor(84, 124);
	tft_print("Point");
	tft_set_cursor(95, 160);
	tft_print("and");
	tft_set_cursor(80, 196);
	tft_print("Shoot");
}

void USART2_IRQHandler(void)
{
	if (USART_GetITStatus(USART2, USART_IT_RXNE) != RESET)
	{
		if (cntPtr < sizeof(image_buffer)) // Prevent buffer overflow
		{
			image_buffer[cntPtr++] = USART_ReceiveData(USART2);
		}
	}
}

void usart2Config(void)
{
	GPIO_InitTypeDef GPIO_InitStructure = {0};
	USART_InitTypeDef USART_InitStructure = {0};
	RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART2, ENABLE);
	RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

	/* USART2 TX-->A.2   RX-->A.3 */
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_2;
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF_PP;
	GPIO_Init(GPIOA, &GPIO_InitStructure);
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_3;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;
	GPIO_Init(GPIOA, &GPIO_InitStructure);

	USART_InitStructure.USART_BaudRate = 115200;
	USART_InitStructure.USART_WordLength = USART_WordLength_8b;
	USART_InitStructure.USART_StopBits = USART_StopBits_1;
	USART_InitStructure.USART_Parity = USART_Parity_No;
	USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
	USART_InitStructure.USART_Mode = USART_Mode_Tx | USART_Mode_Rx;

	nvicConfig();

	USART_Init(USART2, &USART_InitStructure);
	USART_ITConfig(USART2, USART_IT_RXNE, ENABLE);

	USART_Cmd(USART2, ENABLE);
}

void nvicConfig()
{
	NVIC_InitTypeDef NVIC_InitStructure = {0};

	NVIC_InitStructure.NVIC_IRQChannel = USART2_IRQn;
	NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 0;
	NVIC_InitStructure.NVIC_IRQChannelSubPriority = 0;
	NVIC_InitStructure.NVIC_IRQChannelCmd = ENABLE;
	NVIC_Init(&NVIC_InitStructure);
}

void sendGimme()
{
	const char cmd[] = "gimme\n";
	printf("Sending gimme command...\r\n");
	
	// Clear buffer before starting new reception
	memset((void*)image_buffer, 0, sizeof(image_buffer));
	cntPtr = 0;
	image_received = 0;
	timeout_occurred = 0;

	// Send command
	for (uint8_t i = 0; i < strlen(cmd); i++)
	{
		USART_SendData(USART2, cmd[i]);
		while (USART_GetFlagStatus(USART2, USART_FLAG_TXE) == RESET)
			;
	}
	while (USART_GetFlagStatus(USART2, USART_FLAG_TC) == RESET) // Wait for transmission complete
		;
	
	printf("Command sent, starting timeout timer\r\n");
	
	// Start timeout timer
	TIM_SetCounter(TIM1, 0); // Reset counter
	TIM_Cmd(TIM1, ENABLE);
}

u8 checkEndMarker()
{
	const char endMarker[] = "===IMG_END===";
	u8 markerLen = 13;

	if (cntPtr < markerLen)
		return 0; // Not enough data to compare

	// Check if the last 13 bytes match the end marker
	for (uint8_t i = 0; i < markerLen; i++)
	{
		if (image_buffer[cntPtr - markerLen + i] != endMarker[i])
		{
			return 0; // Marker not found
		}
	}

	// End marker found
	printf("END MARKER RECEIVED\n");
	image_received = 1;
	return 1;
}

void TIM1_INT_Init(u16 arr, u16 psc)
{
	NVIC_InitTypeDef NVIC_InitStructure = {0};
	TIM_TimeBaseInitTypeDef TIM_TimeBaseInitStructure = {0};

	RCC_APB2PeriphClockCmd(RCC_APB2Periph_TIM1, ENABLE);

	TIM_TimeBaseInitStructure.TIM_Period = arr;
	TIM_TimeBaseInitStructure.TIM_Prescaler = psc;
	TIM_TimeBaseInitStructure.TIM_ClockDivision = TIM_CKD_DIV1;
	TIM_TimeBaseInitStructure.TIM_CounterMode = TIM_CounterMode_Up;
	TIM_TimeBaseInitStructure.TIM_RepetitionCounter = 0; // Changed from 50 to 0
	TIM_TimeBaseInit(TIM1, &TIM_TimeBaseInitStructure);

	TIM_ClearITPendingBit(TIM1, TIM_IT_Update);

	NVIC_InitStructure.NVIC_IRQChannel = TIM1_UP_IRQn;
	NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 0;
	NVIC_InitStructure.NVIC_IRQChannelSubPriority = 1;
	NVIC_InitStructure.NVIC_IRQChannelCmd = ENABLE;
	NVIC_Init(&NVIC_InitStructure);

	TIM_ITConfig(TIM1, TIM_IT_Update, ENABLE);
}

void TIM1_UP_IRQHandler(void)
{
	if (TIM_GetITStatus(TIM1, TIM_IT_Update) == SET)
	{
		// Timeout occurred
		timeout_occurred = 1;
		TIM_Cmd(TIM1, DISABLE);
		printf("Timeout: Image reception failed\r\n");
	}
	TIM_ClearITPendingBit(TIM1, TIM_IT_Update);
}

void initGPIOS()
{
	GPIO_InitTypeDef GPIO_InitStructure = {0};
	
	RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);
	
	// PB15 as input (button)
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_15;
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU; // Input with pull-up
	GPIO_Init(GPIOB, &GPIO_InitStructure);
	
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_10;
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU; // Input with pull-up
	GPIO_Init(GPIOA, &GPIO_InitStructure);
	
	// PB14 as output (LED or indicator)
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_14;
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
	GPIO_Init(GPIOB, &GPIO_InitStructure);
	
	GPIO_InitStructure.GPIO_Pin = GPIO_Pin_15;	// Indication LED
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
	GPIO_Init(GPIOA, &GPIO_InitStructure);
}

void showProgressBar()
{
	#define PROGRESS_BAR_WIDTH 140
	#define PROGRESS_BAR_HEIGHT 10
	#define PROGRESS_BAR_X 50
	#define PROGRESS_BAR_Y 160

	tft_draw_rect(PROGRESS_BAR_X - 1, PROGRESS_BAR_Y - 1, PROGRESS_BAR_WIDTH + 2, PROGRESS_BAR_HEIGHT + 2, WHITE);
	Delay_Ms(120);

	uint16_t lastFilled = 0;
	for (int progress = 0; progress <= 100; progress++)
	{
		uint16_t filled = (PROGRESS_BAR_WIDTH * progress) / 100;
		if (filled > lastFilled)
		{
			tft_fill_rect(PROGRESS_BAR_X + lastFilled, PROGRESS_BAR_Y, filled - lastFilled, PROGRESS_BAR_HEIGHT, 0xF581); // YELLOW
			lastFilled = filled;
		}
		Delay_Ms(20);
	}
}