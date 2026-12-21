# Bàn giao giao tiếp GPIO DATA + CLK trên ESP32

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

Sửa `link_config` trong `main.c` để chọn bốn chân GPIO khác nhau thuộc nhóm 0–31, năm mức CLK từ cao xuống thấp và tùy chọn `enable_burst`. Trong `app_main()`, Core 0 tạo task RX trên Core 1. Task RX gọi `gpio_link_driver_install(&link_config)` một lần, báo sẵn sàng rồi gọi `gpio_link_read(data, sizeof(data))`. Hàm đọc chờ dữ liệu hợp lệ và trả số byte đã chép. Nếu bộ đệm nhỏ, lần đọc tiếp theo trả phần còn lại của khung.

Hàm `benchmark_write()` ở Core 0 gọi `gpio_link_write()`, lấy thời gian và số lần gửi lại qua `gpio_link_get_tx_stats()` rồi tính goodput. Khi chỉ cần truyền dữ liệu, gọi trực tiếp hàm ghi.

Để thử payload 6 byte, đổi chuỗi mẫu trong `app_main()`. Ví dụ gọi API sau khi khởi tạo như sau.

```c
const char *data = "hahaha";
gpio_link_write(data, strlen(data));
```

Khi gửi mảng byte, truyền độ dài thật của mảng. Ví dụ, gửi cả byte `0x00` ở giữa.

```c
const uint8_t data[] = {0x41, 0x00, 0x42};
gpio_link_write(data, sizeof(data));
```

Hàm ghi hỗ trợ 1–2.048 byte và trả số byte sau khi có ACK hợp lệ. Độ dài 0 trả 0. Với độ dài khác 0, hàm trả `-1` nếu chưa khởi tạo, con trỏ dữ liệu là `NULL` hoặc độ dài vượt 2.048 byte. Chỉ gọi hàm ghi từ task TX.

Ở CPU 240 MHz, payload đến 16 byte có thể dùng chế độ nhanh. Sau READY, TX tạo cạnh xuống trên DATA để đồng bộ, rồi hai nhân dùng lịch 52 chu kỳ CPU mỗi bit. RX thu mẫu vào bộ đệm và giải mã, sau đó phát ACK 1 hoặc 2 µs theo SEQ. Nếu lần gửi nhanh lỗi, TX gửi lại bằng DDR và chờ 8 khung thành công liên tiếp trước khi thử nhanh trở lại. Phần dưới mô tả DDR dùng cho mẫu 79 byte.

## 3. Khung và trình tự truyền

```text
DATA      START           [ Header | Payload | CRC-8 ]
CLK/ACK        READY      [ 1 cạnh CLK cho mỗi bit   ] ACK
```

- **Header** có 1 byte với payload 1–127 byte và 3 byte với payload 128–2.048 byte. Bit 7 của byte đầu là `SEQ`. Bảy bit thấp mang độ dài ngắn hoặc bằng 0 để báo hai byte độ dài tiếp theo, byte thấp trước.
- **Payload và CRC** dùng đúng số byte ứng dụng yêu cầu. CRC-8 chiếm 1 byte và kiểm tra cả header lẫn payload.
- **DDR** dùng cả cạnh lên và cạnh xuống của CLK. Sau mỗi cạnh, TX đặt một bit, RX chờ đủ chu kỳ CPU rồi lấy mẫu. Mỗi byte truyền bit thấp trước. Mẫu `hahaha` dùng 64 cạnh cho 8 byte khung.
- **ACK** được phát trên CLK sau khi kiểm tra khung. Xung thấp danh định 2 µs cho `SEQ=0` hoặc 4 µs cho `SEQ=1`. TX chờ cạnh đầu ACK tối đa 64 µs cho khung đến 128 byte, hoặc 6 ms cho khung lớn hơn. TX gửi lại cùng số thứ tự nếu mất READY, mất CLK hoặc thiếu ACK hợp lệ.
- **Thích nghi** bắt đầu ở 2,4 MHz. RX hạ một bậc khi START, độ dài hoặc CRC lỗi. Các mức lần lượt là 2,4 → 2,0 → 1,5 → 0,75 → 0,375 MHz. Sau 8 khung mới hợp lệ liên tiếp ở mức thấp hơn, RX tăng một bậc.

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

Log sau được ghi trên COM22 với mã ELF bắt đầu bằng `6584ca94c`.

```text
I (271) gpio_clk: BENCHMARK PASS payload_bytes=6 elapsed_us=37, retries=0, goodput=1297297 bit/s
I (271) gpio_rx: ACK seq=0, DDR target_clk_hz=2400000
I (271) gpio_tx: 68 61 68 61 68 61                               |hahaha|
I (271) gpio_rx: 68 61 68 61 68 61                               |hahaha|
```

| Trường | Ý nghĩa |
| --- | --- |
| `BENCHMARK PASS` | TX đã nhận ACK hợp lệ. Đối chiếu thêm byte giữa hai dòng TX/RX để xác nhận nội dung. |
| `payload_bytes=6` | Số byte hữu ích trong khung. |
| `elapsed_us=37` | Thời gian tính từ lần phát START đầu tiên đến ACK được chấp nhận. |
| `retries=0` | Khung được xác nhận ở lần thử đầu. |
| `goodput=1297297 bit/s` | Phần nguyên của `6 × 8 × 1.000.000 / 37`. |
| `ACK seq=0` | RX đã gửi xung ACK cho khung có `SEQ=0`. |
| `DDR target_clk_hz=2400000` | Mức cấu hình CLK mà RX dùng cho khung. |

Goodput dùng số bit payload chia cho tổng thời gian đến ACK, kể cả các lần chờ và gửi lại nếu có. Một dòng payload in tối đa 16 byte theo hex và ASCII. Các byte không in được xuất hiện dưới dạng dấu chấm ở cột ASCII.

Khi bốn lần thử đầu đều lỗi, TX in `Waiting for link` một lần rồi tiếp tục thử. Kiểm tra cặp dây GPIO4–GPIO19 và GPIO18–GPIO5. Nếu thấy `BENCHMARK PASS` sau khi đường truyền hoạt động trở lại, đọc `retries` để biết số lần gửi lại và đối chiếu dữ liệu RX.

## 5. Kết quả bàn giao

Bản `6584ca94c` đã chạy trên bo qua **5 lần reset**, cả 5 lượt đều nhận đúng `hahaha` và có **0 lần gửi lại**. Mỗi lượt mất **37–38 µs**, đạt **1,26–1,30 Mbit/s** ở mức CLK mục tiêu 2,4 MHz. Chiều dài hai dây ở cấu hình này chưa được ghi lại.

Kết quả đo theo chiều dài dây, đổi mức CLK thực tế và phục hồi sau khi nối lại dây đang để trống trong báo cáo. Để kiểm tra quá trình tăng tốc sau 8 khung mới hợp lệ, gửi nhiều khung liên tiếp trong cùng phiên chạy. Demo mặc định gửi một khung mỗi lần reset. [Báo cáo và bảng thực nghiệm](BAO_CAO.md)
