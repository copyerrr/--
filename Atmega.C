#define F_CPU 16000000UL
#include <avr/io.h>
#include <util/delay.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define BAUD 9600
#define MYUBRR F_CPU/16/BAUD-1

// SG90 서보 모터 관련 설정
#define SERVO_PIN PE3  // OC3A (PE3) 핀 사용
#define SERVO_MIN 1000 // 0도 위치 (1ms 펄스)
#define SERVO_MAX 8000 // 180도 위치 (2ms 펄스)

// UART 초기화
void UART_init(unsigned int ubrr) {
	UBRR0H = (unsigned char)(ubrr >> 8);
	UBRR0L = (unsigned char)ubrr;
	UCSR0B = (1 << TXEN0);    // 송신 활성화
	UCSR0C = (1 << UCSZ01) | (1 << UCSZ00);  // 8비트 데이터
}

void UART_transmit(char data) {
	while (!(UCSR0A & (1 << UDRE0)));
	UDR0 = data;
}

void UART_print(const char* str) {
	while (*str) {
		UART_transmit(*str++);
	}
}

// 정수를 문자열로 변환하는 간단한 함수
void int_to_string(int value, char* buffer) {
	int i = 0;
	int is_negative = 0;
	char temp;
	
	// 음수 처리
	if (value < 0) {
		is_negative = 1;
		value = -value;
	}
	
	// 0인 경우 처리
	if (value == 0) {
		buffer[i++] = '0';
		} else {
		// 숫자를 문자로 변환
		while (value > 0) {
			buffer[i++] = '0' + (value % 10);
			value /= 10;
		}
		
		// 음수 부호 추가
		if (is_negative) {
			buffer[i++] = '-';
		}
	}
	
	buffer[i] = '\0';
	
	// 문자열 뒤집기
	int start = 0;
	int end = i - 1;
	while (start < end) {
		temp = buffer[start];
		buffer[start] = buffer[end];
		buffer[end] = temp;
		start++;
		end--;
	}
}

// 부동 소수점을 문자열로 변환하는 간단한 함수
void float_to_string(float value, char* buffer, int precision) {
	// 정수부 추출
	int int_part = (int)value;
	
	// 소수부 추출 및 반올림
	float decimal_part = value - int_part;
	
	// 정수부 문자열로 변환
	int_to_string(int_part, buffer);
	
	// 소수점 추가
	int len = strlen(buffer);
	buffer[len] = '.';
	
	// 소수부 변환
	for (int i = 0; i < precision; i++) {
		decimal_part *= 10;
		buffer[len + 1 + i] = '0' + ((int)decimal_part % 10);
	}
	
	buffer[len + 1 + precision] = '\0';
}

// ADC 초기화
void ADC_init() {
	ADMUX = (1 << REFS0);  // AVCC를 기준 전압으로 설정
	ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);  // ADC 활성화 및 분주비 128
}

uint16_t ADC_read(uint8_t channel) {
	ADMUX = (ADMUX & 0xF0) | (channel & 0x0F);  // 채널 선택
	ADCSRA |= (1 << ADSC);  // 변환 시작
	while (ADCSRA & (1 << ADSC));  // 변환 완료 대기
	return ADC;
}

// SG90 서보 모터 초기화 (ATmega128의 Timer3 사용)
void Servo_init() {
	// 서보 모터 핀을 출력으로 설정
	DDRE |= (1 << SERVO_PIN);
	
	// Timer3 Fast PWM 모드 설정 (ICR3을 TOP으로 사용)
	TCCR3A = (1 << COM3A1) | (1 << WGM31);
	TCCR3B = (1 << WGM33) | (1 << WGM32) | (1 << CS31);  // 분주비 8
	
	// PWM 주기 설정 (20ms = 50Hz)
	ICR3 = 40000;  // 16MHz / 8 / 50Hz = 40,000
	
	// 초기 위치 설정 (0도)
	OCR3A = SERVO_MIN;
}

// 서보 모터를 지정된 각도로 회전
void Servo_setAngle(uint8_t angle) {
	// 각도를 펄스 폭으로 변환 (0-180도 -> 1000-2000 타이머 값)
	uint16_t pulse_width;
	
	if (angle > 180) angle = 180;
	
	pulse_width = SERVO_MIN + (((SERVO_MAX - SERVO_MIN) * (uint32_t)angle) / 180);
	OCR3A = pulse_width;
	
}

// MQ135 센서 측정값을 PPM으로 변환 (CO2 기준)
float calculate_air_quality(uint16_t adc_value) {
	float voltage = adc_value * (5.0 / 1024.0);
	
	// MQ135 센서는 전압과 가스 농도가 비선형적 관계를 가집니다.
	// 아래 수식은 CO2 농도에 대한 간략화된 변환식입니다.
	// 정확한 변환을 위해서는 센서 데이터시트의 보정 곡선을 참고해야 합니다.
	float air_quality_ppm = 100.0 * voltage;
	
	return (air_quality_ppm < 0) ? 0 : air_quality_ppm;
}

// MQ-7 센서 PPM 변환 (CO 가스)
float ADC_to_PPM_CO(uint16_t adc_value) {
	float voltage = (adc_value / 1023.0) * 5.0;
	return (voltage / 5.0) * 100.0;
}

int main(void) {
	float Air = 0; //평균 임계값 측정 변수
	float Co = 0;
	float Airth = 0;
	float Coth = 0;
	char buffer[30];
	char value_buffer[15];
	uint8_t servo_activated = 0;  // 서보 동작 상태를 추적하는 플래그
	
	UART_init(MYUBRR);
	ADC_init();
	Servo_init();  // 서보 모터 초기화
	
	UART_print("Bluetooth connection established\r\n");
	UART_print("Sensors data streaming...\r\n\n");

	int a = 1;
	
	for(int i = 0 ; i < 60 ; i++)
	{
		// MQ135 센서 측정 (대기질)
		uint16_t mq135_adc = ADC_read(0);  // ADC 채널 0 사용
		float air_quality_ppm = calculate_air_quality(mq135_adc);
		
		// MQ-7 센서 측정 (CO 가스)
		uint16_t mq7_value = ADC_read(2);  // ADC 채널 2 사용
		float co_ppm = ADC_to_PPM_CO(mq7_value);
		
		Air += air_quality_ppm;
		Co += co_ppm;	 
		
		_delay_ms(1000);
	}
	Airth = Air / 60; //MQ-135 임계값
	Coth = Co / 60;   //MQ-7 임계값
	
	while (1) {
		// MQ135 센서 측정 (대기질)
		uint16_t mq135_adc = ADC_read(0);  // ADC 채널 0 사용
		float air_quality_ppm = calculate_air_quality(mq135_adc);
		
		// MQ-7 센서 측정 (CO 가스)
		uint16_t mq7_value = ADC_read(2);  // ADC 채널 2 사용
		float co_ppm = ADC_to_PPM_CO(mq7_value);
		// 측정 번호 출력
		UART_print("===== Reading #");
		int_to_string(a, buffer);
		UART_print(buffer);
		UART_print(" =====\r\n");
		
		// 대기질 농도 출력
		UART_print("Air Quality: ");
		float_to_string(air_quality_ppm, value_buffer, 2);
		UART_print(value_buffer);
		UART_print(" ppm\r\n");
		
		// CO 농도 출력
		UART_print("CO Concentration: ");
		float_to_string(co_ppm, value_buffer, 2);
		UART_print(value_buffer);
		UART_print(" ppm\r\n");
		
		UART_print("Air Threshold : ");
		float_to_string(Airth, value_buffer, 2);
		UART_print(value_buffer);
		UART_print("\r\n");
		UART_print("CO Threshold : ");
		float_to_string(Coth, value_buffer, 2);
		UART_print(value_buffer);
		UART_print("\r\n");
		
		// MQ135 센서 값이 70ppm을 초과하면 서보 모터를 90도로 회전
		if (air_quality_ppm >= Airth + 5 && co_ppm >= Coth + 1 && !servo_activated) {
			UART_print("WARNING: Smoking Detect!\r\n");
			for(uint8_t angle = 0; angle <= 90 ; angle += 30) {
				Servo_setAngle(angle);
				_delay_ms(5000);
			}
			
			
			//servo_activated = 1;  // 서보 활성화 상태로 표시
			for(uint8_t angle = 90 ; angle > 0 ; angle -= 30) {
				Servo_setAngle(angle);
				_delay_ms(5000);
			}
			
			Servo_setAngle(0);  // 서보 모터를 0도로 복귀
			servo_activated = 0;  // 서보 비활성화 상태로 표시
		}
		UART_print("\r\n");
		_delay_ms(1000);
		a++;
	}
}
