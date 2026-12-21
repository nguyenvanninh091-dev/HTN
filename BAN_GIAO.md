# Bàn giao giao tiếp GPIO DATA + CLK trên ESP32

**Cập nhật:** Hướng dẫn dưới đây mô tả phiên bản e779811 trước cải tiến. Bản driver tích hợp hiện tại, cách chạy một lượt benchmark và các thay đổi được mô tả tại [CAI_TIEN.md](CAI_TIEN.md).

Bản driver ở commit [e779811](https://github.com/nguyenvanninh091-dev/HTN/commit/e779811) gửi một khung **79 byte** mỗi lần khởi động. Khi kiểm tra trên COM22, cả 5 lượt đều mất **292 µs**, đạt **2,164 Mbit/s** và khớp đủ 79 byte giữa TX và RX.

## 1. Đấu dây và chạy demo

| Dây | Chân phát | Chân nhận | Chức năng |
| --- | --- | --- | --- |
| DATA | GPIO4, Core 0 | GPIO19, Core 1 | START, header, payload và CRC-8 |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0 | READY, cạnh yêu cầu bit và ACK |

Dùng một bo ESP32-WROOM-32. Cả DATA và CLK ở mức cao khi rảnh. Firmware dùng CPU 240 MHz theo `sdkconfig.defaults` và bản build đã kiểm tra. Nếu dùng một `sdkconfig` có sẵn từ bản khác, kiểm tra lại `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ=240`. [Cấu hình mặc định](sdkconfig.defaults)

Mở ESP-IDF Terminal tại thư mục dự án, nối hai dây rồi chạy lần lượt. Phiên bản đã build bằng ESP-IDF 6.0.1. Đổi `COM22` nếu Windows cấp cổng khác cho bo.

```powershell
idf.py build
idf.py -p COM22 flash
idf.py -p COM22 monitor
```

Bản build sinh `build/HTN.bin`. Dùng USB UART ở **115200 baud** để xem log. Bấm EN/RST để chạy lại demo. Mỗi lần khởi động, `app_main()` trên Core 0 gửi một khung sau khi task RX trên Core 1 báo sẵn sàng. [Khai báo thành phần](main/CMakeLists.txt)

## 2. Cấu trúc mã nguồn và cách đổi payload

| File | Trách nhiệm |
| --- | --- |
| [main.c](main/main.c) | Cấu hình chân, tốc độ và task, gửi mẫu 79 byte, tính goodput và in TX/RX dạng hex và ASCII. |
| [gpio_link.h](components/gpio_link/include/gpio_link.h) | Kiểu cấu hình, API cài đặt, đọc, ghi và truy vấn thống kê. |
| [gpio_link.c](components/gpio_link/gpio_link.c) | Đóng khung, kiểm tra CRC, loại bản trùng, gửi lại và ghi nhận thời gian từ START đến ACK. |
| [gpio_phy.h](components/gpio_link/gpio_phy.h) | Khai báo nội bộ dùng chung giữa giao thức và phần điều khiển GPIO. |
| [gpio_phy.c](components/gpio_link/gpio_phy.c) | Cấu hình chân, ngắt, đồng bộ, lấy mẫu, tạo ACK và điều chỉnh tốc độ. |

### Cấu hình trong `main.c`

```c
static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = {2400000, 2000000, 1500000, 750000, 375000},
    .enable_burst = true,
};
```

Chọn bốn chân GPIO hợp lệ, khác nhau, thuộc nhóm 0–31 và có sẵn trên bo. Driver nhận năm mức CLK theo thứ tự từ cao xuống thấp, mỗi mức lớn hơn 0 và tối đa 2.400.000 Hz. Đặt `enable_burst = false` để dùng DDR cho mọi kích thước.

### Gọi driver

| Hàm | Task gọi | Cách dùng |
| --- | --- | --- |
| `gpio_link_driver_install(&link_config)` | RX, Core 1 | Cài đặt một lần. Sau khi thành công, RX báo cho TX bắt đầu gửi. |
| `gpio_link_read(data, sizeof(data))` | RX đã cài driver | Chờ khung hợp lệ rồi trả số byte đã chép. Nếu bộ đệm nhỏ, lần đọc sau lấy phần còn lại. |
| `gpio_link_write(data, length)` | TX, Core 0 | Gửi 1–2.048 byte và chờ ACK hợp lệ. Trả số byte đã gửi. |
| `gpio_link_get_tx_stats()` | TX | Lấy `elapsed_us` và `retries` của lần ghi thành công gần nhất có dữ liệu. |

Với độ dài 0, hàm ghi trả 0. Với độ dài khác 0, hàm trả `-1` nếu chưa cài driver, con trỏ dữ liệu là `NULL` hoặc độ dài vượt 2.048 byte. Dùng một task gửi và một task nhận. Driver dùng thông báo FreeRTOS của task RX để đánh thức task khi có START.

### Đổi payload và đo lại

Thay hai dòng cuối trong `app_main()` bằng một trong các ví dụ dưới đây. Hàm `benchmark_write()` gọi driver, tính goodput rồi in log TX. Task RX in dữ liệu nhận độc lập.

```c
const char *data = "hahaha";
benchmark_write(data, strlen(data));
```

Với dữ liệu nhị phân, truyền số byte của mảng để tính cả byte `0x00` ở giữa.

```c
const uint8_t data[] = {0x41, 0x00, 0x42};
benchmark_write(data, sizeof(data));
```

Build và nạp lại sau khi thay đổi. Mẫu 79 byte mặc định dùng DDR. Hai ví dụ ngắn trên đủ điều kiện để thử burst khi CPU chạy ở 240 MHz và `enable_burst` được bật.

## 3. Khung và trình tự truyền

Sơ đồ dưới đây mô tả DDR với mẫu 79 byte.

```text
DATA      START           [ Header | Payload | CRC-8 ]
CLK/ACK        READY      [ 1 cạnh CLK cho mỗi bit   ] ACK
```

- **Header** có 1 byte với payload 1–127 byte và 3 byte với payload 128–2.048 byte. Bit 7 của byte đầu là `SEQ`. Bảy bit thấp mang độ dài ngắn hoặc bằng 0 để báo hai byte độ dài tiếp theo, byte thấp trước.
- **Payload và CRC** dùng đúng số byte ứng dụng yêu cầu. CRC-8 chiếm 1 byte và kiểm tra cả header lẫn payload.
- **DDR** dùng cả cạnh lên và cạnh xuống của CLK. Sau mỗi cạnh, TX đặt một bit, RX chờ đủ chu kỳ CPU rồi lấy mẫu. Mỗi byte truyền bit thấp trước. Mẫu 79 byte dùng 648 cạnh cho 81 byte khung.
- **ACK** được phát trên CLK sau khi kiểm tra khung. Xung thấp danh định 2 µs cho `SEQ=0` hoặc 4 µs cho `SEQ=1`. TX chờ cạnh đầu ACK tối đa 64 µs cho khung đến 128 byte, hoặc 6 ms cho khung lớn hơn. TX gửi lại cùng số thứ tự nếu mất READY, mất CLK hoặc thiếu ACK hợp lệ.
- **Thích nghi** bắt đầu ở 2,4 MHz. RX hạ một bậc khi gặp lỗi nhận DDR ở START, độ dài hoặc CRC. Các mức lần lượt là 2,4 → 2,0 → 1,5 → 0,75 → 0,375 MHz. Sau 8 khung mới hợp lệ liên tiếp ở mức thấp hơn, RX tăng một bậc.

```mermaid
sequenceDiagram
    participant TX as TX · Core 0
    participant RX as RX · Core 1
    TX->>RX: Kéo DATA thấp để phát START
    RX-->>TX: Kéo CLK thấp để báo READY
    TX->>RX: Đưa DATA lên cao
    RX-->>TX: Đưa CLK lên cao
    loop Mỗi bit của header, payload và CRC-8
        RX-->>TX: Đổi mức CLK
        TX->>RX: Đặt bit trên DATA
        Note right of RX: Chờ đủ chu kỳ CPU rồi lấy mẫu
    end
    alt Độ dài và CRC hợp lệ
        RX-->>TX: Trả ACK 2 hoặc 4 µs theo SEQ
        Note over TX,RX: TX đảo SEQ sau ACK hợp lệ. RX chỉ giao khung mới.
    else Khung lỗi
        Note over TX,RX: TX hết hạn chờ ACK và thử lại với cùng SEQ
    end
```

## 4. Đọc log và đo goodput

Dòng đo trên COM22 của bản ELF `1c7eb11dd` như sau.

```text
I (271) gpio_clk: BENCHMARK PASS payload_bytes=79 elapsed_us=292, retries=0, goodput=2164383 bit/s
```

| Trường | Cách kiểm tra |
| --- | --- |
| `BENCHMARK PASS` | TX đã nhận ACK hợp lệ. Đối chiếu thêm các dòng hex để xác nhận nội dung. |
| `payload_bytes=79` | Tổng số byte ứng dụng gửi. Header và CRC chiếm thêm hai byte trên dây. |
| `elapsed_us=292` | Thời gian từ lần thử đầu đến ACK hợp lệ, kể cả chờ và gửi lại. |
| `retries=0` | TX nhận ACK ngay lần đầu. |
| `goodput=2164383 bit/s` | Phần nguyên của `79 × 8 × 1.000.000 / 292`. |

Các dòng `gpio_tx` và `gpio_rx` có thể xen kẽ. Gom riêng từng nhãn theo thứ tự xuất hiện. Mỗi bên phải có 5 dòng gồm 16, 16, 16, 16 và 15 byte. Đối chiếu từng byte hex giữa hai bên. Cột ASCII dùng dấu chấm cho byte không in được. Nội dung mẫu sau khi ghép là

```text
Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen
```

## 5. Kiểm tra khi chạy demo

- **Cần thử burst.** Dùng payload 1–16 byte, CPU 240 MHz và bật `enable_burst`. TX phát cạnh đồng bộ sau READY. Hai nhân truyền theo lịch 52 chu kỳ CPU/bit. ACK có độ rộng 1 hoặc 2 µs tùy `SEQ`. Nếu lỗi, TX chuyển sang DDR và đợi 8 khung thành công liên tiếp ngay lần đầu trước khi cho phép thử burst lại.
- **Thấy `Waiting for link`.** TX đã thất bại bốn lần và đang tiếp tục thử. Kiểm tra GPIO4–GPIO19 và GPIO18–GPIO5. Khi có `BENCHMARK PASS`, xem `retries` và đối chiếu đủ dữ liệu RX.
- **Cần thử thay đổi tốc độ.** Gửi nhiều khung trong cùng phiên chạy. Mỗi lần reset, RX trở lại mức CLK đầu tiên. Log mặc định chỉ cho biết thời gian, số lần gửi lại, goodput và nội dung. Để xác nhận mức CLK thực tế, cần đo tín hiệu hoặc bổ sung ghi nhận mức CLK đang dùng.

Chiều dài dây của lần đo 79 byte chưa được ghi lại. Kết quả theo chiều dài dây và thời gian phục hồi còn chờ thử nghiệm. [Báo cáo và bảng thực nghiệm](BAO_CAO.md)
