# Bàn giao driver GPIO DATA + CLK trên ESP32

Bản demo gửi **một khung 79 byte sau mỗi lần khởi động**. CLK cấu hình cố định 3 MHz. Mở [báo cáo](BAO_CAO.md) để xem lưu đồ, timing, kết quả thực nghiệm và giới hạn của bản này.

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

Sau các dòng khởi động của ESP-IDF, ứng dụng chỉ ghi các nhãn `TX`, `RX` và `goodput`. Dưới đây là một lượt đo của bản cuối, lược bớt log hệ thống.

```text
I (271) TX: 4e 67 75 79 65 6e 20 56 61 6e 20 4e 69 6e 68 20 |Nguyen Van Ninh |
I (271) TX: 6e 69 6e 68 20 6e 67 75 79 65 6e 20 76 61 6e 20 |ninh nguyen van |
I (271) TX: 6e 69 6e 68 20 76 61 6e 20 6e 67 75 79 65 6e 20 |ninh van nguyen |
I (281) TX: 6e 69 6e 68 20 6e 67 75 79 65 6e 20 76 61 6e 20 |ninh nguyen van |
I (291) TX: 6e 69 6e 68 20 76 61 6e 20 6e 67 75 79 65 6e    |ninh van nguyen|
I (301) RX: 4e 67 75 79 65 6e 20 56 61 6e 20 4e 69 6e 68 20 |Nguyen Van Ninh |
I (301) RX: 6e 69 6e 68 20 6e 67 75 79 65 6e 20 76 61 6e 20 |ninh nguyen van |
I (311) RX: 6e 69 6e 68 20 76 61 6e 20 6e 67 75 79 65 6e 20 |ninh van nguyen |
I (321) RX: 6e 69 6e 68 20 6e 67 75 79 65 6e 20 76 61 6e 20 |ninh nguyen van |
I (321) RX: 6e 69 6e 68 20 76 61 6e 20 6e 67 75 79 65 6e    |ninh van nguyen|
I (331) goodput: 2065359 bit/s
```

1. Ghép theo từng nhãn. Mỗi bên có 5 dòng, lần lượt 16, 16, 16, 16 và 15 byte. So sánh từng byte hex. Dấu chấm ở cột ASCII biểu thị byte không in được.
2. `TX` in trước khi gửi. `RX` chỉ in sau khi nhận khung hợp lệ, loại bản trùng. `goodput` xuất hiện sau khi lần ghi nhận được ACK và RX đã in xong.
3. Thời gian đo lấy bằng `esp_timer_get_time()` bao quanh `gpio_link_write()`. Với 79 byte trong 306 µs, kết quả là `floor(79 × 8.000.000 / 306) = 2.065.359 bit/s`. Các mốc như `I (271)` và `I (331)` gồm thời gian in UART, không dùng để tính goodput.
4. Dòng hệ thống `Returned from app_main()` là bình thường. Task RX tiếp tục chờ. Không có lần gửi thứ hai cho đến khi reset hoặc thay đổi ứng dụng.

## 4. Bố cục và API

| File | Trách nhiệm |
| --- | --- |
| [main.c](main/main.c) | Cấu hình GPIO và CLK, tạo RX, gửi mẫu từ task chính, in hex/ASCII và đo goodput. |
| [gpio_link.h](components/gpio_link/include/gpio_link.h) | Kiểu cấu hình và ba hàm công khai. |
| [gpio_link.c](components/gpio_link/gpio_link.c) | Độ dài, SEQ, CRC-8, gửi lại, loại trùng và đọc từng phần. |
| [gpio_phy.h](components/gpio_link/gpio_phy.h) | Giao diện nội bộ và giới hạn kích thước khung. |
| [gpio_phy.c](components/gpio_link/gpio_phy.c) | Cấu hình GPIO, ngắt START, DDR, lấy mẫu, timeout và ACK. |
| [CMake ứng dụng](main/CMakeLists.txt) và [CMake driver](components/gpio_link/CMakeLists.txt) | Khai báo component và phụ thuộc. |

Ứng dụng chỉ cần include `"gpio_link.h"` để dùng driver. Dùng một task TX và một task RX. Cấu hình hiện tại được khai báo trong `main.c`.

```c
static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = 3000000,
};
```

| Hàm | Cách dùng |
| --- | --- |
| `gpio_link_driver_install(&link_config)` | Gọi một lần trong task RX. Chờ `ESP_OK` trước khi TX gửi. |
| `gpio_link_write(data, length)` | TX chờ ACK hợp lệ rồi trả số byte đã gửi. Trả 0 khi độ dài bằng 0, trả -1 nếu chưa cài, con trỏ không hợp lệ hoặc vượt 2.048 byte. |
| `gpio_link_read(buffer, capacity)` | Gọi từ đúng task đã cài driver. Chờ dữ liệu, trả số byte đã chép. Nếu buffer nhỏ thì lần đọc tiếp lấy phần còn lại. Dung lượng 0 trả 0, sai task hoặc buffer NULL với dung lượng dương trả -1. |

Driver dùng thông báo mặc định của task RX để đánh thức khi có START. Không dùng chung thông báo này cho việc khác. Hai thông báo gửi về task chính trong demo báo RX đã cài xong driver và đã in xong khung đầu tiên.

## 5. Đổi dữ liệu ứng dụng

Thay hai dòng khai báo `data` và `length` trong `app_main()`. Giữ nguyên lời gọi `gpio_link_write(data, length)`.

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

Build và nạp lại sau khi đổi. Một lần ghi nhận từ 1 đến 2.048 byte. Driver tự chọn header ngắn hoặc mở rộng. Khi chuyển sang gửi liên tục, cần sửa cả phần đồng bộ in log vì demo chỉ báo hoàn tất lần nhận đầu tiên.

## 6. Xử lý sự cố và đo bổ sung

| Hiện tượng | Kiểm tra |
| --- | --- |
| `No module named 'yaml'` | Kích hoạt môi trường ESP-IDF trước khi gọi `idf.py`. Kiểm tra `idf.py --version`. |
| COM22 đang bận | Đóng Serial Monitor hoặc công cụ khác đang giữ cổng. |
| Không vào được chế độ nạp, báo `0x13` | Khi esptool đang kết nối, giữ BOOT, nhấn rồi thả EN/RST và thả BOOT sau khi vào chế độ nạp. |
| Có TX mà chưa có RX | Kiểm tra GPIO4–19 và GPIO18–5. Khi rảnh hai dây phải cao. Quan sát DATA xuống thấp và CLK trả READY. Driver tự thử lại, không in cảnh báo. |
| Có RX nhưng chưa có goodput | Kiểm tra ACK ở GPIO5. Nếu TX không nhận ACK hợp lệ, RX có thể đã giao dữ liệu và sẽ loại bản trùng. |
| Có `TEST PASS` hoặc bộ đếm lỗi | Kiểm tra lại firmware đã nạp. Đây là định dạng của bản đo nhiều khung trước khi dọn code. |

**Đo bằng PulseView.** Chọn `fx2lafw`, 24 MS/s và 50 triệu mẫu (khoảng 2,08 giây). Bấm Run rồi reset ngay. Tìm START trên DATA, READY trên CLK, 648 cạnh dữ liệu và ACK khoảng 2 µs cho lần gửi đầu. Khung 79 byte có header `0x4F`, payload và CRC-8. Nếu gặp `Capture failed`, quét lại thiết bị USB bằng driver `fx2lafw` và kiểm tra log của PulseView. CLK 3 MHz là mức cấu hình. Đo tần số trung bình bằng `647 / (2 × thời gian giữa cạnh dữ liệu đầu và cuối tính bằng giây)`.

**Đo theo chiều dài dây.** Giữ nguyên firmware, payload và cách mắc đầu đo. Ghi chiều dài từng dây, số lần khởi động, số lần khớp đủ 79 byte và goodput từng lượt. Báo riêng lượt chưa hoàn thành. Log hiện tại không đếm retry. Muốn thống kê số lần gửi lại, đối chiếu START và SEQ trên dạng sóng.

**Thử phục hồi.** Ngắt một dây trước khi bắt đầu lượt gửi, sau đó nối lại đúng cặp chân trong lúc TX đang chờ. Không reset giữa hai thời điểm. Ghi thời gian từ lúc nối lại đến ACK hợp lệ và kiểm tra RX chỉ giao một bản payload. Lặp lại với dây còn lại. Driver không giới hạn tổng thời gian chờ, vì vậy cần ghi rõ thời gian quan sát khi thử thất bại.
