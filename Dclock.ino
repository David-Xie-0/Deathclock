#include <Wire.h>
#include <RTClib.h>

#define CHIP1_ADDR 0x70 
#define CHIP2_ADDR 0x71  

const uint8_t DAY_START_HOUR   = 7;   
const uint8_t NIGHT_START_HOUR = 22; 


const uint8_t DAY_BRIGHTNESS   = 15;
const uint8_t NIGHT_BRIGHTNESS = 4;



const uint8_t SEG_DIGIT[10] = {
  0b00111111, // 0 = a b c d e f
  0b00000110, // 1 = b c
  0b01011011, // 2 = a b d e g
  0b01001111, // 3 = a b c d g
  0b01100110, // 4 = f g b c
  0b01101101, // 5 = a f g c d
  0b01111101, // 6 = a f g e d c
  0b00000111, // 7 = a b c
  0b01111111, // 8 = a b c d e f g
  0b01101111  // 9 = a b c d f g
};
const uint8_t SEG_BLANK = 0x00;

RTC_DS3231 rtc;


uint8_t buf1[16], buf2[16];

DateTime birthDT;
bool haveBirth = false;


uint8_t currentBrightness = 255; // impossible value forces first set


void ht16k33Begin(uint8_t addr, uint8_t brightness) {
  Wire.beginTransmission(addr);
  Wire.write(0x21); // oscillator on
  Wire.endTransmission();

  Wire.beginTransmission(addr);
  Wire.write(0x81); // display on, blink off
  Wire.endTransmission();

  Wire.beginTransmission(addr);
  Wire.write(0xE0 | (brightness & 0x0F)); // brightness 0..15
  Wire.endTransmission();

  // clear
  uint8_t zeroes[16]; for (int i=0;i<16;i++) zeroes[i]=0x00;
  Wire.beginTransmission(addr);
  Wire.write(0x00);
  Wire.write(zeroes, 16);
  Wire.endTransmission();
}

void ht16k33Push(uint8_t addr, uint8_t *buf16) {
  Wire.beginTransmission(addr);
  Wire.write(0x00);
  Wire.write(buf16, 16);
  Wire.endTransmission();
}

// NEW: change brightness at runtime
void ht16k33SetBrightness(uint8_t addr, uint8_t brightness) {
  Wire.beginTransmission(addr);
  Wire.write(0xE0 | (brightness & 0x0F));
  Wire.endTransmission();
}

void clearBuffers() {
  for (int i=0;i<16;i++){ buf1[i]=0; buf2[i]=0; }
}

void drawDigit(uint8_t digitIndex, uint8_t segMask) {
  uint8_t row = digitIndex % 5;    
  uint8_t addrIndex = row * 2;   
  if (digitIndex < 5) {
    buf1[addrIndex] = segMask;    
  } else {
    buf2[addrIndex] = segMask;
  }
}

void showString10(const char* s10) {
  clearBuffers();
  for (uint8_t i=0;i<10;i++) {
    char c = s10[i];
    uint8_t seg = SEG_BLANK;
    if (c >= '0' && c <= '9') seg = SEG_DIGIT[c - '0'];
    drawDigit(i, seg);
  }
  ht16k33Push(CHIP1_ADDR, buf1);
  ht16k33Push(CHIP2_ADDR, buf2);
}

void secondsTo10(uint64_t secs, char out[11]) {
  char tmp[32];
  // convert
  uint8_t idx = 0;
  if (secs == 0) {
    strcpy(tmp, "0");
  } else {
    // manual convert
    uint64_t v = secs;
    char rev[32]; uint8_t ri=0;
    while (v > 0) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
    // reverse
    for (int i=ri-1;i>=0;i--) tmp[idx++] = rev[i];
    tmp[idx] = '\0';
  }


  size_t len = strlen(tmp);
  if (len >= 10) {
    memcpy(out, tmp + (len - 10), 10);
  } else {
    size_t pad = 10 - len;
    for (size_t i=0;i<pad;i++) out[i] = '0';
    memcpy(out + pad, tmp, len);
  }
  out[10] = '\0';
}

bool readBirthFromSerial(DateTime &dt) {
  Serial.println(F("\nEnter birthdate as YYYY-MM-DD, then press Enter:"));
  String line = "";
  uint32_t t0 = millis();
  while (millis() - t0 < 60000) { // 60s to type
    if (Serial.available()) {
      char c = Serial.read();
      if (c == '\r') continue;
      if (c == '\n') break;
      line += c;
    }
  }
  if (line.length() < 8) return false;

  int year = line.substring(0,4).toInt();
  int month= line.substring(5,7).toInt();
  int day  = line.substring(8,10).toInt();
  if (year < 1900 || year > 2200 || month<1 || month>12 || day<1 || day>31) return false;

  dt = DateTime(year, month, day, 0, 0, 0);
  return true;
}

DateTime targetFromBirth(const DateTime &b) {
  const double years = 78.39;
  const double daysPerYear = 365.2425;
  double totalDays = years * daysPerYear; // ≈ 28629.7 days
  // Split into days + remaining seconds
  long days = (long)totalDays;
  double fracDay = totalDays - days;
  long extraSeconds = (long)(fracDay * 86400.0 + 0.5);

  DateTime d = b + TimeSpan(days, 0, 0, 0);
  d = d + TimeSpan(0, 0, 0, extraSeconds);
  return d;
}

uint8_t desiredBrightnessForHour(uint8_t hour) {
  // Day: [07:00, 22:00), Night: otherwise
  if (hour >= DAY_START_HOUR && hour < NIGHT_START_HOUR) return DAY_BRIGHTNESS;
  return NIGHT_BRIGHTNESS;
}

// Apply brightness to both chips (only if changed)
void maybeUpdateBrightness(uint8_t desired) {
  if (desired == currentBrightness) return;
  ht16k33SetBrightness(CHIP1_ADDR, desired);
  ht16k33SetBrightness(CHIP2_ADDR, desired);
  currentBrightness = desired;
}

void setup() {
  Serial.begin(115200);
  Wire.begin(); // Nano: SDA=A4, SCL=A5

  // RTC init
  if (!rtc.begin()) {
    Serial.println(F("RTC not found! (Check wiring)"));
  } else {
    if (rtc.lostPower()) {
      Serial.println(F("RTC has lost power, set it to compile time."));
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
  }

  ht16k33Begin(CHIP1_ADDR, NIGHT_BRIGHTNESS);
  ht16k33Begin(CHIP2_ADDR, NIGHT_BRIGHTNESS);
  currentBrightness = NIGHT_BRIGHTNESS;

  // Prompt for birthdate
  showString10("0000000000");
  delay(50);
  haveBirth = readBirthFromSerial(birthDT);
  if (!haveBirth) {
    Serial.println(F("Invalid/timeout. Using example: 2010-12-07"));
    birthDT = DateTime(2010,12,7,0,0,0);
    haveBirth = true;
  }

  // Set initial brightness based on current hour
  DateTime now = rtc.now();
  maybeUpdateBrightness(desiredBrightnessForHour(now.hour()));

  Serial.print(F("Birthdate set to: "));
  Serial.print(birthDT.year()); Serial.print('-');
  Serial.print(birthDT.month()); Serial.print('-');
  Serial.println(birthDT.day());
}

void loop() {
  DateTime now = rtc.now();

  maybeUpdateBrightness(desiredBrightnessForHour(now.hour()));

  DateTime target = targetFromBirth(birthDT);

  int64_t diffSec = (int64_t)target.unixtime() - (int64_t)now.unixtime();
  if (diffSec < 0) diffSec = 0;

  char s[11];
  secondsTo10((uint64_t)diffSec, s);
  showString10(s);

  if (millis() % 5000 < 30) {
    Serial.print(F("Remaining seconds: ")); Serial.println(s);
    Serial.print(F("Brightness: ")); Serial.println(currentBrightness);
  }

  delay(200);
}
