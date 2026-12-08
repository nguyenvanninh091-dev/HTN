# Bàn giao giao tiếp GPIO DATA + CLK trên ESP32

Hai task trên hai core của cùng một ESP32 trao đổi qua hai dây GPIO. Ứng dụng chọn payload bằng cách gọi `gpio_link_write(data, length)`. Mã khởi động cấu hình đường truyền và tạo task RX. Việc gửi bắt đầu khi ứng dụng gọi hàm ghi. [`main.c`](main/main.c)

## 1. Đấu dây và chạy demo

| Dây      | Chân phát      | Chân nhận      | Vai trò                                                       |
| --------- | ---------------- | ---------------- | -------------------------------------------------------------- |
| DATA      | GPIO4 · Core 0  | GPIO19 · Core 1 | Yêu cầu START, `LEN + SEQ`, payload, CRC8                  |
| CLK / ACK | GPIO18 · Core 1 | GPIO5 · Core 0  | Báo sẵn sàng, nhịp lấy mẫu và xung xác nhận sau khung |

`app_main()` chạy trên Core 0 và gọi `gpio_link_write()`. Task `gpio_rx` chạy trên Core 1 và gọi `gpio_link_read()`. Cả DATA và CLK ở mức cao khi rảnh. USB UART dùng để đọc log ở **115200 baud**. Hai dây GPIO mang dữ liệu của giao thức.

Mở ESP-IDF Terminal tại `D:\HTN\HTN`, nối dây và chạy các lệnh sau. Đổi `COM22` nếu Windows cấp cổng khác cho bo.

```powershell
idf.py build
idf.py -p COM22 flash
idf.py -p COM22 monitor
```

[`main/CMakeLists.txt`](main/CMakeLists.txt) đăng ký `main.c`, tạo firmware [`build/HTN.bin`](build/HTN.bin). Mở monitor rồi bấm EN/RST để đo lại. Demo gọi API từ `app_main()` trên Core 0 sau khi RX sẵn sàng.

```c
const char *data = "hahaha";
gpio_link_write(data, strlen(data));
```

`data` do ứng dụng cung cấp. Với chuỗi văn bản, truyền `strlen(data)`. Với mảng byte, truyền số byte cần gửi, kể cả byte `0x00`. Hàm trả số byte khi có ACK, `0` với độ dài 0 và `-1` nếu con trỏ rỗng với độ dài khác 0 hoặc độ dài vượt 2.048 byte.

## 2. Khung truyền và cách lấy mẫu

```text
DATA  [ Yêu cầu START ] [ LEN + SEQ 1 hoặc 3 B ] [ Payload 1–2048 B ] [ CRC8 1 B ]
CLK   [ RX sẵn sàng   ] [             8 nhịp cho mỗi byte              ] [ ACK ]
```

| Thành phần  | Cách mã hóa                                                                                                                                                                                                                                                                                                                                           |
| ------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| START         | TX kéo DATA thấp để đánh thức RX bằng ngắt GPIO. RX báo sẵn sàng bằng xung thấp 12 µs trên CLK. Lần đầu, TX thấy đủ xung thì đưa DATA lên cao sớm. Nếu không thấy đủ xung hoặc đang gửi lại, TX giữ DATA thấp ít nhất 160 µs. RX đợi cạnh lên của DATA rồi giữ khoảng nghỉ 24 µs trước nhịp đầu. |
| `LEN + SEQ` | Bit 7 của byte đầu là `SEQ`, 7 bit thấp là `LEN`. Giá trị `LEN` từ 1 đến 127 là độ dài trực tiếp. Giá trị 0 báo RX đọc thêm hai byte độ dài, byte thấp trước, cho payload 128–2.048 byte.                                                                                                                            |
| Payload       | Các byte ứng dụng cần gửi. Ví dụ `hahaha` có 6 byte ASCII `68 61 68 61 68 61` (hex).                                                                                                                                                                                                                                                         |
| CRC8          | Một byte tính trên toàn bộ `LEN + SEQ` và payload bằng `esp_rom_crc8_le(0, ...)`. RX kiểm tra CRC trước khi gửi ACK.                                                                                                                                                                                                                      |

Core 1 kéo **CLK xuống thấp** để bắt đầu một bit. Core 0 thấy mức thấp thì đặt bit lên DATA và giữ tới khi CLK lên cao. Core 1 **đọc DATA ngay trước khi đưa CLK lên cao**. Mỗi byte truyền từ bit thấp đến bit cao. CLK đặt danh định **1,2 MHz** và được tạo bằng phần mềm. Với 6 byte payload, `LEN + SEQ` 1 byte, payload 6 byte và CRC8 1 byte tạo **64 nhịp CLK**. Với khung dài, RX chèn khoảng nghỉ 64 µs giữa các nhóm 128 byte để hai core có thể xử lý ngắt.

### ACK, timeout và gửi lại

- Ở lần thử đầu, TX chờ cạnh xuống của READY tối đa 80 µs và cạnh lên tiếp theo tối đa 40 µs. RX chờ DATA lên cao tối đa 320 µs sau khi phát READY. Nếu hết thời gian chờ, RX quay về chờ yêu cầu mới.
- Khi CRC đúng, RX đợi 40 µs rồi kéo CLK thấp một lần. Xung dài **24 µs cho `seq=0`** hoặc **48 µs cho `seq=1`**. TX chấp nhận độ rộng trong khoảng ±8 µs quanh giá trị tương ứng.
- TX chờ xung ACK bắt đầu tối đa **6 ms** sau khi gửi xong. Nếu mất CLK, hết hạn chờ hoặc ACK sai độ rộng, TX đợi rồi gửi lại đúng khung với cùng `seq`. Những lần lỗi đầu cách nhau một tick FreeRTOS. Từ lần lỗi thứ tư, TX chờ 50 ms giữa các lần thử.
- TX chỉ đổi `seq` sau ACK hợp lệ. Khi RX gặp lại một khung hợp lệ mang cùng `seq` với khung vừa nhận, RX vẫn trả ACK và bỏ bản trùng. Nhờ vậy, việc mất ACK chỉ làm truyền lại trên dây.

## 3. Lưu đồ xử lý

### TX trên Core 0

```markdown
flowchart TD
    A[Chờ lời gọi gpio_link_write] --> B[Tạo LEN + SEQ, payload và CRC8]
    B --> C[Bắt đầu đo thời gian]
    C --> D[Kéo DATA thấp để yêu cầu START]
    D --> P{Lần đầu và thấy đủ xung READY?}
    P -- Có --> R[Đưa DATA lên cao sớm]
    P -- Không --> S[Giữ DATA thấp đủ 160 µs rồi đưa lên cao]
    R --> E[Gửi từng bit theo CLK của RX]
    S --> E
    E --> F{Gửi đủ bit và nhận đúng ACK?}
    F -- Có --> G[Đổi seq và kết thúc đo]
    F -- Lỗi hoặc timeout --> H[Tăng retries và chờ gửi lại]
    H --> D
    G --> I[In log rồi trả số byte đã gửi]
```

### RX trên Core 1

```c
flowchart TD
    A[Bật ngắt DATA và chờ yêu cầu START] --> B[Phát xung READY 12 µs trên CLK]
    B --> J{DATA lên cao trước timeout?}
    J -- Không --> K[Đưa CLK về mức cao]
    K --> A
    J -- Có --> C[Chờ 24 µs rồi phát nhịp đọc LEN + SEQ]
    C --> D{Độ dài từ 1 đến 2048 byte?}
    D -- Không --> A
    D -- Có --> E[Đọc payload và CRC8 theo CLK]
    E --> F{CRC đúng?}
    F -- Không --> A
    F -- Có --> G[Phát ACK trên CLK theo seq]
    G --> H{Trùng seq vừa nhận?}
    H -- Có --> A
    H -- Không --> I[Lưu seq và giao payload cho ứng dụng]
    I --> A
```

## 4. Cách đo goodput và đọc log

1. Giữ cùng chiều dài dây và payload khi so sánh. Mở monitor 115200 baud rồi cho ứng dụng gọi `gpio_link_write(data, length)` để chạy một lần đo mới.
2. TX lấy `t_start` bằng `esp_timer_get_time()` ngay trước lần phát START đầu tiên, sau khi đã chuẩn bị header và CRC. TX lấy `t_end` sau khi kiểm tra ACK hợp lệ. Thời gian này bao gồm START, truyền khung, kiểm tra CRC phía RX, ACK và các lần chờ hoặc gửi lại nếu có. Thời gian khởi động bo, chuẩn bị khung và in log nằm ngoài khoảng đo.
3. RX chấp nhận khung theo độ dài và CRC8. TX in `BENCHMARK PASS` sau khi nhận ACK hợp lệ. Dùng các dòng này để tính và so sánh goodput.

Log `gpio_tx` hiện payload đã gửi. Log `gpio_rx` hiện payload đã nhận và số thứ tự ACK đã trả trên CLK. Mỗi dòng hiển thị tối đa 16 byte, gồm hex và cột ASCII. Cột ASCII dùng dấu `.` cho byte không in được. Số byte TX nằm ở `payload_bytes` trong `BENCHMARK PASS`.

```text
elapsed_us = t_end - t_start
goodput_B/s = payload_bytes × 1 000 000 / elapsed_us
```

Chỉ các byte payload được tính vào tử số. START, header, CRC, ACK và các bản gửi lại tiêu tốn thời gian trên đường truyền. Firmware lấy phần nguyên theo B/s. Muốn đổi sang kB/s, chia cho 1.000. Muốn đổi sang kbit/s, nhân với 8 rồi chia cho 1.000.

```text
I (270) gpio_clk: BENCHMARK PASS payload_bytes=6 elapsed_us=237, retries=0, goodput=25316 B/s, clk_hz=1200000
```

| Trường              | Cách đọc                                                                                             |
| --------------------- | ------------------------------------------------------------------------------------------------------- |
| `I (270)`           | Log mức Info ở khoảng 270 ms kể từ khi khởi động. Thời gian của khung nằm ở `elapsed_us`. |
| `BENCHMARK PASS`    | RX kiểm tra CRC hợp lệ và TX nhận được ACK.                                                     |
| `payload_bytes=6`   | Số byte hữu ích của khung demo.                                                                     |
| `elapsed_us=237`    | Thời gian từ lần START đầu đến ACK được chấp nhận.                                          |
| `retries=0`         | Số lần gửi thêm sau lần thử đầu tiên.                                                          |
| `goodput=25316 B/s` | `6 × 1.000.000 / 237`, xấp xỉ 25,32 kB/s.                                                          |
| `clk_hz=1200000`    | Tần số CLK danh định đặt trong firmware.                                                          |

Nếu bốn lần thử đầu đều lỗi, firmware in một dòng `BENCHMARK WAIT`. `first_ready=1` nghĩa là TX đã thấy xung READY ở lần đầu. `stage=data_clk` nghĩa là lần thử thứ tư thiếu nhịp CLK để gửi hết khung. `stage=ack` nghĩa là TX đã gửi hết khung và chưa nhận được ACK hợp lệ. Firmware tiếp tục gửi lại để phục hồi khi đường truyền hoạt động trở lại.

Kết quả trên COM22 với payload `hahaha` ở bản DATA + CLK dùng CRC8, trước khi đổi tên và sắp lại mã nguồn.

| Lần | Trạng thái | Thời gian đến ACK | Retry |    Goodput |
| ---- | ------------ | -------------------: | ----: | ---------: |
| 1    | PASS         |              237 µs |     0 | 25.316 B/s |
| 2    | PASS         |              238 µs |     0 | 25.210 B/s |
| 3    | PASS         |              238 µs |     0 | 25.210 B/s |

Đây là goodput của **một khung 6 byte**, tính đến ACK. Chiều dài dây của lần đo này chưa được ghi lại. Để so sánh các cấu hình dây, ghi riêng chiều dài dây DATA và dây CLK, giữ nguyên firmware và payload, rồi ghi `PASS`, `elapsed_us`, `retries` và `goodput` qua nhiều lần reset cho mỗi cấu hình. Với dây bị ngắt, TX tiếp tục thử nên có thể chưa thấy dòng `BENCHMARK` cho tới khi khung được xác nhận.
