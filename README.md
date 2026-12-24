# ESP32 GPIO Link

Giao thức truyền dữ liệu giữa hai nhân của **ESP32-WROOM-32** qua hai dây GPIO trên cùng một bo mạch. Dự án sử dụng ESP-IDF và FreeRTOS. Nhân 0 gửi dữ liệu, nhân 1 tạo xung đồng hồ, lấy mẫu và xác nhận từng khung.

Trong phép thử với payload 128 byte, hệ thống nhận đúng **6.000/6.000 khung** và đạt khoảng **2,22 Mbit/s** khi đo từ đầu Header đến hết ACK.

[Nối mạch](#wiring) · [Tải và chạy](#quickstart) · [Chế độ hoạt động](#modes) · [Đọc kết quả](#results) · [Xử lý sự cố](#troubleshooting)

## Tính năng

- Truyền một chiều trên dây DATA. Dây CLK dùng để đồng bộ và gửi ACK.
- Truyền một bit trên mỗi cạnh lên và cạnh xuống của CLK (DDR).
- Hỗ trợ dữ liệu nhị phân từ 1 đến 2.048 byte mỗi khung.
- Kiểm tra CRC-8, tự gửi lại khi thiếu ACK hợp lệ và dùng bit SEQ để nhận biết khung trùng.
- Tự điều chỉnh CLK mục tiêu trong khoảng 2–3 MHz, mỗi lần 50 kHz.

Hai task điều khiển GPIO bằng phần mềm. UART chỉ dùng để nạp firmware và xem log trên máy tính.

<a id="wiring"></a>
## Phần cứng và cách nối mạch

Chuẩn bị một bo ESP32-WROOM-32 có hai nhân, một cáp USB truyền dữ liệu và hai dây nối GPIO. Cả hai đầu của mỗi dây đều nằm trên **cùng một bo**.

```text
      TX Task · Core 0                    RX Task · Core 1

      GPIO4  (D4)  ─────── DATA ───────►  GPIO18 (D18)
      GPIO5  (D5)  ◄──── CLK / ACK ─────  GPIO2  (D2)
```

| Dây | Nối hai chân | Chức năng |
| --- | --- | --- |
| DATA | D4 ↔ D18 | TX xuất dữ liệu tại GPIO4, RX đọc tại GPIO18 |
| CLK | D2 ↔ D5 | RX phát xung và ACK tại GPIO2, TX đọc tại GPIO5 |

> [!IMPORTANT]
> Trước khi nối dây, kiểm tra `link_config` trong [main/main.c](main/main.c). Nếu chân GPIO trong mã bạn tải về khác sơ đồ trên, hãy dùng đúng cặp `data_out` ↔ `data_in` và `clk_out` ↔ `clk_in` của firmware sẽ nạp. Ngắt nguồn khi thay dây.

<a id="quickstart"></a>
## Tải và chạy

Môi trường đã thử nghiệm gồm **ESP-IDF v6.0.1**, target `esp32` và CPU 240 MHz. Nếu chưa cài ESP-IDF, xem [hướng dẫn của Espressif](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/).

### 1. Tải mã nguồn

Mở terminal đã kích hoạt môi trường ESP-IDF và chạy

```bash
git clone https://github.com/nguyenvanninh091-dev/HTN.git
cd HTN
```

Bạn cũng có thể chọn **Code → Download ZIP** trên GitHub, giải nén rồi mở terminal tại thư mục chứa `CMakeLists.txt`, `main/` và `components/`.

### 2. Build firmware

Khi thiết lập dự án lần đầu, chọn target ESP32 rồi biên dịch

```bash
idf.py set-target esp32
idf.py build
```

Sau khi build thành công, firmware ứng dụng nằm tại `build/HTN.bin`. Những lần tiếp theo chỉ cần chạy `idf.py build` nếu muốn biên dịch riêng.

### 3. Nạp và mở Serial Monitor

Kết nối bo với máy tính qua USB. Trên Windows, mở **Device Manager → Ports (COM & LPT)** để tìm cổng của bo. Thay `COM22` trong lệnh dưới đây bằng cổng thực tế.

```bash
idf.py -p COM22 flash monitor
```

Trên Linux, tên cổng thường có dạng `/dev/ttyUSB0`. Nếu chỉ muốn xem log của firmware đã nạp, chạy `idf.py -p COM22 monitor`. Nhấn **Ctrl + ]** để thoát Monitor.

<a id="modes"></a>
## Chế độ hoạt động

Đặt `BENCHMARK_MODE` trong [main/main.c](main/main.c), sau đó nạp lại firmware.

| Giá trị | Chế độ | Hoạt động |
| --- | --- | --- |
| `0` | Gửi bản tin | Gửi chuỗi `Nguyen` mỗi 500 ms, in nội dung TX, RX và goodput |
| `1` | Benchmark (mặc định) | Chạy 6 lượt, mỗi lượt 1.000 khung, mỗi khung 128 byte |

Ở chế độ gửi bản tin, thay chuỗi trong `tx_task()` để thử dữ liệu khác. Chương trình tự tính số byte và bỏ ký tự kết thúc chuỗi.

```c
static const uint8_t data[] = "Nguyen";
const size_t length = sizeof(data) - 1;
```

Ở chế độ benchmark, hai byte đầu của payload chứa số thứ tự khung. RX kiểm tra độ dài, thứ tự và nội dung từng byte. Sau 6 lượt, nhấn **EN/RST** để chạy lại.

<a id="results"></a>
## Đọc kết quả

Ví dụ một lượt benchmark trên Serial Monitor

```text
I (771) bench: PASS round=1 frames=1000 matched=1000 mismatches=0 bytes/frame=128 total_header_to_ack_ns=460983441 goodput=2221337 bit/s
I (771) bench: clk_target_hz first=3000000 last=3000000 down=0
```

| Trường | Ý nghĩa |
| --- | --- |
| `matched` / `mismatches` | Số khung khớp / không khớp với dữ liệu RX mong đợi |
| `total_header_to_ack_ns` | Tổng thời gian từ bit đầu Header đến hết ACK của các lần gửi thành công, tính bằng ns |
| `goodput` | Số bit payload khớp chia cho tổng thời gian Header → ACK tính bằng giây |
| `first` / `last` | CLK mục tiêu đầu và cuối lượt, tính bằng Hz |
| `down` | Số lần driver thực sự giảm CLK trong lượt |

Trong ví dụ trên, RX nhận đúng 1.000 khung × 128 byte. Goodput bằng `1.000 × 128 × 8 / 0,460983441 ≈ 2,22 Mbit/s`.

Phép đo này loại trừ thời gian bắt tay, các lần gửi thất bại và khoảng nghỉ giữa các khung. Vì vậy, một lượt vẫn có thể báo `PASS` dù đã phải truyền lại. Để đánh giá thời gian phục hồi sau khi mất kết nối, cần xem thêm mốc thời gian của các lượt.

## Giao thức truyền

```text
START / READY → Header → Payload → CRC-8 → ACK
```

TX gửi bit thấp trước (LSB first). Header dài 1 byte với payload từ 1 đến 127 byte, hoặc 3 byte với payload từ 128 đến 2.048 byte. RX kiểm tra CRC-8 trước khi phát xung ACK trên CLK. Khung trùng được xác nhận lại nhưng chỉ chuyển lên ứng dụng một lần.

Khi RX từ chối khung, driver giảm CLK mục tiêu 50 kHz, thấp nhất 2 MHz. Mỗi khung mới nhận đúng giúp tăng lại 50 kHz đến mức `clock_hz` đã cấu hình. Tần số CLK thực tế còn phụ thuộc thời gian CPU thực thi các lệnh GPIO.

## Cấu trúc mã nguồn

| Tệp | Chức năng |
| --- | --- |
| [main/main.c](main/main.c) | Cấu hình GPIO, tạo hai task và chọn chế độ chạy |
| [gpio_link.h](components/gpio_link/include/gpio_link.h) | API khởi tạo, gửi, nhận và đọc thống kê |
| [gpio_link.c](components/gpio_link/gpio_link.c) | Đóng gói khung, kiểm tra CRC, xử lý SEQ và truyền lại |
| [gpio_phy.c](components/gpio_link/gpio_phy.c) | Điều khiển GPIO, lấy mẫu, tạo ACK và điều chỉnh CLK |
| [sdkconfig.defaults](sdkconfig.defaults) | Cấu hình mặc định của ESP-IDF |

<a id="troubleshooting"></a>
## Xử lý sự cố

| Hiện tượng | Cách kiểm tra |
| --- | --- |
| Không tìm thấy `idf.py` hoặc báo thiếu `yaml` | Mở ESP-IDF Terminal và chạy `idf.py --version` để kiểm tra môi trường |
| Cổng COM báo `Access is denied` | Đóng Serial Monitor hoặc ứng dụng khác đang giữ cổng |
| Dừng ở `Connecting...` hoặc báo `Wrong boot mode` | Thử tháo dây D2 ↔ D5 khi nạp. Giữ BOOT, nhấn rồi thả EN/RST và thả BOOT khi quá trình nạp bắt đầu. Ngắt nguồn, nối lại dây rồi cấp nguồn để chạy |
| Chỉ thấy log TX hoặc benchmark không hoàn tất | Kiểm tra hai cặp dây và cấu hình chân. TX chờ ACK hợp lệ và sẽ tiếp tục thử gửi khi chưa nhận được ACK |
| Không thấy kết quả sau khi mở Monitor | Kiểm tra tốc độ 115200 baud và nhấn EN/RST để chạy lại từ đầu |
