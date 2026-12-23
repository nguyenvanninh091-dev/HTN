# Bàn giao driver GPIO DATA + CLK trên ESP32

Bản demo gửi **một khung 79 byte sau mỗi lần khởi động**. CLK khởi đầu 3 MHz, tự giảm xuống 2 MHz hoặc 1 MHz sau một khung lỗi và tăng một mức sau mười khung mới hợp lệ liên tiếp. Số liệu trong báo cáo thuộc bản trước khi rút gọn. Mở [báo cáo](BAO_CAO.md) để xem lưu đồ, timing, kết quả thực nghiệm và giới hạn của bản này.

## 1. Đấu dây

Dùng một ESP32-WROOM-32 và hai dây nối trực tiếp. Ngắt nguồn khi đấu dây lần đầu.

| Dây     | Chân phát      | Chân nhận      | Chức năng                         |
| ------- | -------------- | -------------- | --------------------------------- |
| DATA    | GPIO4, Core 0  | GPIO19, Core 1 | START, header, payload và CRC-8   |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0  | READY, cạnh yêu cầu bit và ACK    |

Hai đầu cùng bo nên đã chung GND. Khi dùng logic analyzer, nối thêm GND của thiết bị đo với GND bo. Không nối chân CLK riêng của máy đo. Trong bản ghi đã xác minh, D0 là DATA, D1 là CLK. Kiểm tra lại bằng dạng sóng nếu đổi dây đo. Kênh CLK có chuỗi cạnh đều và xung ACK cuối khung.

## 2. Build, nạp và chạy

Đã thử với ESP-IDF 6.0.1 trên Windows, target `esp32`. Mở terminal đã kích hoạt ESP-IDF ở thư mục chứa [CMakeLists.txt](CMakeLists.txt). Thay `COM22` bằng cổng của bo nếu khác.

```powershell
idf.py --version
idf.py build
idf.py -p COM22 flash monitor
```

- [sdkconfig.defaults](sdkconfig.defaults) chọn CPU 240 MHz khi tạo cấu hình mới. Với `sdkconfig` có sẵn, kiểm tra `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ=240` và `CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0=y`. Cần bật cả hai nhân.
- Firmware ứng dụng ở `build/HTN.bin`. Lệnh `flash` dùng cả bootloader và bảng phân vùng của bản build.
- Monitor chạy ở 115200 baud. Nhấn EN/RST để gửi lại mẫu khi monitor đã mở. Thoát monitor bằng `Ctrl+]` trước khi công cụ khác dùng cổng.
- Nếu chỉ cần xem firmware đã nạp, dùng `idf.py -p COM22 monitor`.

## 3. Kiểm tra kết quả

Sau các dòng khởi động của ESP-IDF, ứng dụng in một dòng thống kê khi TX nhận ACK hợp lệ và RX đã nhận khung đầu tiên. Dạng log:

```text
gpio_clk: BENCHMARK PASS payload_bytes=79 elapsed_us=<thời gian>, retries=<số lần gửi lại>, goodput=<tốc độ> bit/s
```

Thời gian đo lấy bằng `esp_timer_get_time()` bao quanh `gpio_link_write()`. Goodput bằng số bit payload chia cho thời gian đo. Khi cần đối chiếu từng byte, có thể tạm thêm `ESP_LOG_BUFFER_HEXDUMP` ở TX và RX ngoài khoảng đo.

Dòng hệ thống `Returned from app_main()` là bình thường sau khi tạo hai task TX và RX. TX kết thúc sau khi gửi, RX tiếp tục chờ. Không có lần gửi thứ hai cho đến khi reset hoặc thay đổi ứng dụng.

## 4. Bố cục và API

| File | Trách nhiệm |
| --- | --- |
| [main.c](main/main.c) | Tạo RX, gửi mẫu từ task TX và in thống kê truyền. |
| [gpio_link.h](components/gpio_link/include/gpio_link.h) | Giới hạn payload và các hàm công khai. |
| [gpio_link.c](components/gpio_link/gpio_link.c) | Độ dài, SEQ, CRC-8, gửi lại, loại trùng và đọc nguyên payload. |
| [gpio_phy.h](components/gpio_link/gpio_phy.h) | Giao diện nội bộ và giới hạn kích thước khung. |
| [gpio_phy.c](components/gpio_link/gpio_phy.c) | Cấu hình GPIO, ngắt START, DDR, lấy mẫu, timeout và ACK. |
| [CMake ứng dụng](main/CMakeLists.txt) và [CMake driver](components/gpio_link/CMakeLists.txt) | Khai báo component và phụ thuộc. |

Ứng dụng chỉ cần include `"gpio_link.h"` để dùng driver. Dùng một task TX và một task RX. Sơ đồ chân và các mức CLK được khai báo trong gpio_phy.c.

| Hàm | Cách dùng |
| --- | --- |
| `gpio_link_driver_install()` | Gọi một lần trong task RX. Chờ `ESP_OK` trước khi TX gửi. |
| `gpio_link_write(data, length)` | TX chờ ACK hợp lệ rồi trả số byte đã gửi. Trả 0 khi độ dài bằng 0, trả -1 nếu chưa cài, con trỏ không hợp lệ hoặc vượt 2.048 byte. |
| `gpio_link_read(buffer, capacity)` | Gọi từ đúng task đã cài driver. Chờ dữ liệu, trả số byte đã chép. Buffer phải có ít nhất 2.048 byte. Dung lượng 0 trả 0, sai task hoặc buffer NULL với dung lượng dương trả -1. |

Driver dùng thông báo mặc định của task RX để đánh thức khi có START. Không dùng chung thông báo này cho việc khác. Hai thông báo gửi về task TX trong demo báo RX đã cài xong driver và đã nhận xong khung đầu tiên.

## 5. Đổi dữ liệu ứng dụng

Thay hai dòng khai báo `data` và `length` trong `tx_task()`. Giữ nguyên lời gọi `gpio_link_write(data, length)`.

**Chuỗi 6 byte**, bỏ ký tự kết thúc chuỗi C

```c
static const uint8_t data[] = "hahaha";
const size_t length = sizeof(data) - 1;
```

**Dữ liệu nhị phân 4 byte**, giữ cả byte 0 ở cuối

```c
static const uint8_t data[] = {0x00, 0x48, 0xff, 0x00};
const size_t length = sizeof(data);
```

Build và nạp lại sau khi đổi. Một lần ghi nhận từ 1 đến 2.048 byte. Driver dùng header 3 byte gồm SEQ ở bit 7 của byte đầu và độ dài little-endian ở hai byte sau. Khi chuyển sang gửi liên tục, cần sửa cả phần đồng bộ hoàn tất nhận vì demo chỉ báo hoàn tất lần nhận đầu tiên.

## 6. Xử lý sự cố và đo bổ sung

| Hiện tượng | Kiểm tra |
| --- | --- |
| `No module named 'yaml'` | Kích hoạt môi trường ESP-IDF trước khi gọi `idf.py`. Kiểm tra `idf.py --version`. |
| COM22 đang bận | Đóng Serial Monitor hoặc công cụ khác đang giữ cổng. |
| Không vào được chế độ nạp, báo `0x13` | Khi esptool đang kết nối, giữ BOOT, nhấn rồi thả EN/RST và thả BOOT sau khi vào chế độ nạp. |
| Có TX mà chưa có RX | Kiểm tra GPIO4–19 và GPIO18–5. Khi rảnh hai dây phải cao. Quan sát DATA xuống thấp và CLK trả READY. Driver tự thử lại, không in cảnh báo. |
| Có RX nhưng chưa có goodput | Kiểm tra ACK ở GPIO5. Nếu TX không nhận ACK hợp lệ, RX có thể đã giao dữ liệu và sẽ loại bản trùng. |
| Có `TEST PASS` hoặc bộ đếm lỗi | Kiểm tra lại firmware đã nạp. Đây là định dạng của bản đo nhiều khung trước khi dọn code. |

**Đo bằng PulseView.** Chọn `fx2lafw`, 24 MS/s và 50 triệu mẫu (khoảng 2,08 giây). Bấm Run rồi reset ngay. Tìm START trên DATA, READY trên CLK, 664 cạnh dữ liệu và ACK khoảng 2 µs cho lần gửi đầu. Khung 79 byte có header `00 4F 00`, payload và CRC-8. Nếu gặp `Capture failed`, quét lại thiết bị USB bằng driver `fx2lafw` và kiểm tra log của PulseView. CLK 3 MHz là mức cấu hình. Đo tần số trung bình bằng `663 / (2 × thời gian giữa cạnh dữ liệu đầu và cuối tính bằng giây)`.

**Đo theo chiều dài dây.** Giữ nguyên firmware, payload và cách mắc đầu đo. Ghi chiều dài từng dây, số lần khởi động, số lần khớp đủ 79 byte và goodput từng lượt. Báo riêng lượt chưa hoàn thành. Log hiện tại ghi `retries`, là số lần gửi lại của khung được ACK; giá trị 0 nghĩa là thành công ngay lần gửi đầu.

**Thử phục hồi.** Ngắt một dây trước khi bắt đầu lượt gửi, sau đó nối lại đúng cặp chân trong lúc TX đang chờ. Không reset giữa hai thời điểm. Ghi thời gian từ lúc nối lại đến ACK hợp lệ và kiểm tra RX chỉ giao một bản payload. Lặp lại với dây còn lại. Driver không giới hạn tổng thời gian chờ, vì vậy cần ghi rõ thời gian quan sát khi thử thất bại.
