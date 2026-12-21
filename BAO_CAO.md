# Báo cáo thiết kế giao tiếp GPIO giữa hai nhân ESP32

## 1. Mô tả bài toán

Thiết kế giao tiếp giữa task TX và task RX chạy trên hai nhân của cùng một bo ESP32. Hai task truyền dữ liệu nhị phân qua dây nối vật lý giữa các chân GPIO. Thiết kế hướng đến goodput cao, kiểm tra tính toàn vẹn của khung và tự điều chỉnh tốc độ theo lỗi quan sát được trên đường truyền.

## 2. Ràng buộc thiết kế

- Dùng một bo ESP32-WROOM-32, lập trình bằng ESP-IDF.
- Task TX chạy trên Core 0, task RX chạy trên Core 1.
- Dùng hai dây tín hiệu với chức năng do giao thức quy định.
- Truyền và nhận qua GPIO bằng phần mềm. Không dùng UART, SPI, I2C hoặc I2S cho đường truyền và không thêm linh kiện trên đường truyền. USB UART dùng để đọc log thử nghiệm.

## 3. Kiến trúc và giao thức

| Dây | Chân phát | Chân nhận | Vai trò |
| --- | --- | --- | --- |
| DATA | GPIO4, Core 0 | GPIO19, Core 1 | START và các bit của khung |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0 | READY, nhịp yêu cầu bit và xung ACK |

`app_main()` trên Core 0 tạo task RX trên Core 1. Task RX gọi `gpio_link_driver_install(&link_config)` để áp dụng cấu hình trong `main.c`, báo sẵn sàng rồi nhận bằng `gpio_link_read()`. Core 0 gửi bằng `gpio_link_write(data, length)`. Ứng dụng truyền con trỏ và số byte, nên payload có thể chứa giá trị `0x00`. [Ứng dụng](main/main.c) · [Giao thức](components/gpio_link/gpio_link.c) · [Điều khiển GPIO](components/gpio_link/gpio_phy.c)

Các phép đo ở mục 5 dùng bản DDR có mã ELF ghi trong bảng thực nghiệm. Phiên bản component còn hỗ trợ truyền theo chu kỳ CPU cho payload đến 16 byte ở 240 MHz. [Cách chọn chế độ truyền](BAN_GIAO.md)

### 3.1. Định dạng khung

```text
[ Header 1 hoặc 3 byte ][ Payload 1–2.048 byte ][ CRC-8 1 byte ]
```

| Trường | Quy định |
| --- | --- |
| Byte đầu của header | Bit 7 mang `SEQ`. Bảy bit thấp mang độ dài payload 1–127 byte. Giá trị 0 báo có hai byte độ dài mở rộng. |
| Độ dài mở rộng | Hai byte, byte thấp đi trước, dùng cho payload 128–2.048 byte. RX loại độ dài mở rộng ngoài khoảng này. |
| Payload | Đúng số byte do ứng dụng truyền vào hàm ghi. |
| CRC-8 | Tính bằng `esp_rom_crc8_le(0, ...)` trên toàn bộ header và payload. |

Khung gửi `hahaha` với `SEQ=0` gồm header `06`, payload `68 61 68 61 68 61` và một byte CRC-8. Khung có 8 byte, sử dụng 64 cạnh CLK để truyền dữ liệu. START, READY và ACK nằm ngoài chuỗi byte của khung.

### 3.2. Đồng bộ và lấy mẫu DDR

1. Khi rảnh, DATA và CLK đều ở mức cao. TX kéo DATA xuống để phát START. RX kéo CLK xuống để báo READY. TX đưa DATA lên cao, rồi RX đưa CLK lên cao để kết thúc bắt tay.
2. RX chờ 1 µs, sau đó đổi mức CLK để yêu cầu từng bit. TX đặt bit trên DATA khi thấy cạnh CLK. RX đếm chu kỳ CPU từ sau thao tác ghi CLK, chờ đủ khoảng thiết lập rồi đọc DATA trước cạnh kế tiếp.
3. Mỗi cạnh lên hoặc cạnh xuống yêu cầu một bit, tương đương 2 bit mỗi chu kỳ CLK. Trong mỗi byte, bit thấp nhất đi trước. RX đọc độ dài từ header để xác định số byte cần lấy mẫu. Với khung dài, RX chèn khoảng nghỉ 64 µs giữa các nhóm 128 byte để xử lý ngắt.
4. RX kiểm tra độ dài và CRC-8. Nếu khung hợp lệ, RX kéo CLK thấp để trả ACK danh định 2 µs cho `SEQ=0` hoặc 4 µs cho `SEQ=1`. TX chấp nhận độ rộng đo được trong khoảng ±0,5 µs quanh mức tương ứng.

### 3.3. Xử lý lỗi, gửi lại và phục hồi

| Sự kiện | Xử lý |
| --- | --- |
| TX chờ READY | Chờ CLK xuống thấp tối đa 320 µs. Sau khi đưa DATA lên cao, chờ CLK trở lại cao tối đa 40 µs. |
| RX chờ kết thúc START | Chờ DATA lên cao tối đa 320 µs, rồi trả CLK về cao. Nếu hết hạn, bỏ lần nhận. |
| TX mất cạnh CLK khi gửi | Giới hạn thời gian theo byte là 64 µs, hoặc 256 µs ở byte đầu mỗi nhóm 128 byte. Khi hết hạn, TX đưa DATA về cao và thử lại. |
| RX thấy độ dài mở rộng không hợp lệ hoặc CRC sai | Bỏ khung, không phát ACK và chờ DATA về cao trước khi nhận START tiếp theo. |
| TX chờ ACK | Giữ bit cuối tối đa khoảng 8 µs trong lúc chờ cạnh đầu ACK. Giới hạn chờ cạnh đầu là 64 µs với khung tối đa 128 byte hoặc 6 ms với khung lớn hơn. ACK sai độ rộng cũng được tính là lỗi. |

TX chỉ đảo `SEQ` khi nhận ACK hợp lệ. Nếu mất ACK, TX gửi lại khung với cùng `SEQ`. RX xác nhận lại bản gửi trùng nhưng chỉ giao payload một lần.

Sau lỗi đầu tiên, TX chờ 32 µs rồi thử lại. Sau lỗi thứ hai và thứ ba, TX nghỉ một tick FreeRTOS. Từ lỗi thứ tư, TX dùng khoảng chờ cấu hình 50 ms và in `Waiting for link` một lần. Hàm ghi tiếp tục thử đến khi có ACK, nên có thể chờ lâu khi dây bị ngắt. Một lượt START mới cho phép bắt tay lại khi đường truyền phục hồi.

## 4. Cơ chế thích nghi và giới hạn hiệu năng

RX bắt đầu ở mức CLK mục tiêu 2,4 MHz, với CPU 240 MHz. Mỗi khi nhận khung lỗi do START, độ dài hoặc CRC, RX giảm một mức nếu còn mức thấp hơn. Sau 8 khung mới hợp lệ liên tiếp ở một mức thấp hơn, RX tăng một mức. Khung gửi trùng do mất ACK được xác nhận lại và bỏ qua khi đếm số khung hợp lệ để tăng tốc.

| Mức CLK mục tiêu (MHz) | Số chu kỳ CPU chờ trước khi lấy mẫu mỗi bit |
| ---: | ---: |
| 2,4 | 50 |
| 2,0 | 60 |
| 1,5 | 80 |
| 0,75 | 160 |
| 0,375 | 320 |

Các mức trên xác định khoảng chờ lấy mẫu trong phần mềm. Chu kỳ CLK thực trên dây còn gồm thời gian truy cập GPIO và thực thi vòng lặp. Chưa có phép đo dạng sóng để xác nhận tần số thực.

- Khoảng thiết lập bit phải đủ cho TX nhận cạnh CLK, cập nhật DATA và RX đọc được mức ổn định. Dây dài hoặc nhiễu có thể làm giảm biên thời gian này.
- Header, CRC, bắt tay và ACK chiếm thời gian cố định. Với mẫu 6 byte, 6 trong 8 byte của khung là payload.
- Khoảng nghỉ giữa các nhóm byte cho phép xử lý ngắt nhưng làm tăng thời gian truyền khung dài. Gửi lại làm tăng thời gian hoàn thành ngay cả khi payload cuối cùng khớp.

## 5. Phương pháp đo và kết quả thực nghiệm

### 5.1. Đo goodput theo payload

TX lấy mốc bằng `esp_timer_get_time()` ngay trước lần phát START đầu tiên, sau khi đã chuẩn bị khung. TX lấy mốc cuối ngay sau khi chấp nhận ACK. Khoảng đo gồm bắt tay, truyền khung, kiểm tra CRC tại RX, ACK và mọi lần chờ hoặc gửi lại. Thời gian chuẩn bị khung và in log nằm ngoài phép đo.

```text
elapsed_us     = t_end - t_start
goodput_bit/s  = payload_bytes × 8 × 1.000.000 / elapsed_us
```

Payload được tính một lần cho mỗi khung đã xác nhận. Firmware ghi phần nguyên theo bit/s. `DDR target_clk_hz` là mức CLK mục tiêu do RX chọn. Mốc dạng `I (271)` là thời điểm in log sau khởi động, tính bằng mili giây.

### 5.2. Đo trên bo với khung 6 byte

Đọc COM22 ở 115200 baud qua 5 lần reset. Mỗi lần khởi động, firmware gửi một khung `hahaha`. Mã ELF trên cả 5 log bắt đầu bằng `6584ca94c` và khớp với bản build. CPU chạy ở 240 MHz, mức CLK mục tiêu ghi nhận là 2,4 MHz. Chiều dài hai dây trong lần đo này chưa được ghi lại.

| Lần reset | TX/RX khớp | `elapsed_us` (µs) | Số lần gửi lại | Goodput (bit/s) |
| ---: | :---: | ---: | ---: | ---: |
| 1 | Có | 38 | 0 | 1.263.157 |
| 2 | Có | 38 | 0 | 1.263.157 |
| 3 | Có | 37 | 0 | 1.297.297 |
| 4 | Có | 37 | 0 | 1.297.297 |
| 5 | Có | 37 | 0 | 1.297.297 |

```text
I (271) gpio_clk: BENCHMARK PASS payload_bytes=6 elapsed_us=37, retries=0, goodput=1297297 bit/s
I (271) gpio_rx: ACK seq=0, DDR target_clk_hz=2400000
I (271) gpio_tx: 68 61 68 61 68 61                               |hahaha|
I (271) gpio_rx: 68 61 68 61 68 61                               |hahaha|
```

Cả 5 lượt đều nhận đúng 6 byte ngay lần đầu. Goodput đạt **1,26–1,30 Mbit/s**. Vì mỗi phép đo bắt đầu bằng reset và gửi một khung, cả 5 lượt đều có `SEQ=0`. Chưa có log trên bo cho `SEQ=1`, payload chứa `0x00`, khung dài hoặc chuỗi nhiều khung liên tiếp.

### 5.3. Goodput và thích nghi theo chiều dài dây

**Chưa có số liệu.** Khi đo, giữ cùng firmware và payload, ghi chiều dài từng dây, mức CLK mục tiêu, số lần gửi lại và goodput. Thử nhiều khung liên tiếp trong cùng một phiên chạy để quan sát RX giảm và tăng mức CLK. Reset giữa các lượt đo sẽ đưa RX về mức khởi đầu.

| Dây DATA (cm) | Dây CLK (cm) | Payload (byte) | Lượt TX/RX khớp / tổng | Số lần gửi lại | Mức CLK quan sát (MHz) | Goodput (bit/s) |
| ---: | ---: | ---: | :---: | ---: | --- | ---: |
| | | | | | | |

### 5.4. Phục hồi khi mất kết nối

**Chưa có số liệu trên bo.** Để thử, ngắt từng dây trước lượt gửi, chờ TX báo `Waiting for link`, rồi nối lại trong khi TX còn thử. Ghi thời gian từ khi nối lại đến ACK hợp lệ và số bản payload RX giao.

| Tình huống | Kết quả sau khi nối lại | Thời gian phục hồi | Số payload RX giao |
| --- | --- | ---: | ---: |
| Ngắt rồi nối lại DATA | | | |
| Ngắt rồi nối lại CLK | | | |

## 6. Kết luận

Trên cấu hình dây đã thử, giao thức truyền đúng payload 6 byte qua GPIO trong cả 5 lượt và vượt mục tiêu goodput 1 Mbit/s. Mã nguồn có xử lý CRC-8, ACK, gửi lại và thay đổi mức CLK theo lỗi. Các mục 5.3 và 5.4 còn chờ phép đo trên bo để đánh giá tác động của chiều dài dây và khả năng phục hồi. [Tài liệu bàn giao](BAN_GIAO.md)
