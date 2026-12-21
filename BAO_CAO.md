# Báo cáo thiết kế giao tiếp GPIO giữa hai nhân ESP32

**Ghi chú phiên bản:** Nội dung dưới đây ghi lại thiết kế và phép đo của phiên bản e779811 trước cải tiến. Xem [CAI_TIEN.md](CAI_TIEN.md) để đối chiếu driver mới và kết quả F2 khi nhóm cập nhật báo cáo thực nghiệm.

## 1. Mô tả bài toán

Thiết kế giao tiếp giữa task TX và task RX chạy trên hai nhân của cùng một bo ESP32. Hai task truyền dữ liệu nhị phân qua dây nối vật lý giữa các chân GPIO. Thiết kế hướng đến goodput cao, kiểm tra tính toàn vẹn của khung và tự điều chỉnh tốc độ theo lỗi quan sát được trên đường truyền.

## 2. Ràng buộc thiết kế

- Dùng một bo ESP32-WROOM-32, lập trình bằng ESP-IDF.
- Task TX chạy trên Core 0, task RX chạy trên Core 1.
- Dùng hai dây tín hiệu với chức năng do giao thức quy định.
- Truyền và nhận qua GPIO bằng phần mềm. Không dùng UART, SPI, I2C hoặc I2S cho đường truyền và không thêm linh kiện trên đường truyền. USB UART dùng để đọc log thử nghiệm.

## 3. Kiến trúc và giao thức

| Dây    | Chân phát    | Chân nhận    | Vai trò                                |
| ------- | -------------- | -------------- | --------------------------------------- |
| DATA    | GPIO4, Core 0  | GPIO19, Core 1 | START và các bit của khung           |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0  | READY, nhịp yêu cầu bit và xung ACK |

`app_main()` trên Core 0 tạo task RX trên Core 1. Task RX gọi `gpio_link_driver_install(&link_config)` để áp dụng cấu hình trong `main.c`, báo sẵn sàng rồi nhận bằng `gpio_link_read()`. Core 0 gửi bằng `gpio_link_write(data, length)`. Ứng dụng truyền con trỏ và số byte, nên payload có thể chứa giá trị `0x00`. [Ứng dụng](main/main.c) · [Giao thức](components/gpio_link/gpio_link.c) · [Điều khiển GPIO](components/gpio_link/gpio_phy.c)

Cấu hình mặc định chọn DDR cho mẫu 79 byte. Với payload từ 1 đến 16 byte, driver có thể dùng chế độ truyền nhanh theo chu kỳ CPU (burst). [Cách chọn chế độ truyền](BAN_GIAO.md)

### 3.1. Định dạng khung

```text
[ Header 1 hoặc 3 byte ][ Payload 1–2.048 byte ][ CRC-8 1 byte ]
```

| Trường               | Quy định                                                                                                                |
| ---------------------- | ------------------------------------------------------------------------------------------------------------------------- |
| Byte đầu của header | Bit 7 mang `SEQ`. Bảy bit thấp mang độ dài payload 1–127 byte. Giá trị 0 báo có hai byte độ dài mở rộng. |
| Độ dài mở rộng    | Hai byte, byte thấp đi trước, dùng cho payload 128–2.048 byte. RX loại độ dài mở rộng ngoài khoảng này.    |
| Payload                | Đúng số byte do ứng dụng truyền vào hàm ghi.                                                                      |
| CRC-8                  | Tính bằng `esp_rom_crc8_le(0, ...)` trên toàn bộ header và payload.                                               |

Mẫu thử có 79 byte payload. Trong lần gửi đầu, `SEQ=0` và độ dài 79 tạo thành header `0x4F`. Cộng một byte CRC-8, khung gồm **81 byte**, tương ứng **648 cạnh CLK** ở chế độ DDR. START, READY và ACK nằm ngoài chuỗi byte này.

### 3.2. Đồng bộ và lấy mẫu DDR

1. Khi rảnh, DATA và CLK đều ở mức cao. TX kéo DATA xuống để phát START. RX kéo CLK xuống để báo READY. TX đưa DATA lên cao, rồi RX đưa CLK lên cao để kết thúc bắt tay.
2. RX chờ 1 µs, sau đó đổi mức CLK để yêu cầu từng bit. TX đặt bit trên DATA khi thấy cạnh CLK. RX đếm chu kỳ CPU từ sau thao tác ghi CLK, chờ đủ khoảng thiết lập rồi đọc DATA trước cạnh kế tiếp.
3. Mỗi cạnh lên hoặc cạnh xuống yêu cầu một bit, tương đương 2 bit mỗi chu kỳ CLK. Trong mỗi byte, bit thấp nhất đi trước. RX đọc độ dài từ header để xác định số byte cần lấy mẫu. Với khung dài, RX chèn khoảng nghỉ 64 µs giữa các nhóm 128 byte để xử lý ngắt.
4. RX kiểm tra độ dài và CRC-8. Nếu khung hợp lệ, RX kéo CLK thấp để trả ACK danh định 2 µs cho `SEQ=0` hoặc 4 µs cho `SEQ=1`. TX chấp nhận độ rộng đo được trong khoảng ±0,5 µs quanh mức tương ứng.

### 3.3. Chế độ burst cho khung ngắn

Với CPU 240 MHz, `enable_burst = true` và payload 1–16 byte, TX có thể thử burst ở lần gửi đầu tiên. Sau READY, RX theo dõi DATA trong 1 µs. Cạnh xuống của DATA trong cửa sổ này báo bắt đầu burst. Nếu DATA vẫn cao, RX bắt đầu tạo các cạnh CLK cho DDR.

TX đặt bit đầu sau 120 chu kỳ CPU tính từ thao tác phát tín hiệu đồng bộ. RX bù 12 chu kỳ cho thời gian phát hiện cạnh. Hai bên dùng lịch 52 chu kỳ/bit, cộng thêm 48 chu kỳ giữa các byte và 160 chu kỳ sau header để RX giải mã độ dài. RX lưu mẫu GPIO vào bộ đệm 576 byte, giải mã payload và CRC sau khi thu đủ mẫu. ACK danh định là 1 µs cho `SEQ=0` hoặc 2 µs cho `SEQ=1`.

### 3.4. Xử lý lỗi, gửi lại và phục hồi

| Sự kiện                                                  | Xử lý                                                                                                                                                                                                                      |
| ---------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| TX chờ READY                                              | Chờ CLK xuống thấp tối đa 320 µs. Sau khi đưa DATA lên cao, chờ CLK trở lại cao tối đa 40 µs.                                                                                                                 |
| RX chờ kết thúc START                                   | Chờ DATA lên cao tối đa 320 µs, rồi trả CLK về cao. Nếu hết hạn, bỏ lần nhận.                                                                                                                                  |
| TX mất cạnh CLK khi gửi                                 | Giới hạn thời gian theo byte là 64 µs, hoặc 256 µs ở byte đầu mỗi nhóm 128 byte. Khi hết hạn, TX đưa DATA về cao và thử lại.                                                                             |
| RX thấy độ dài mở rộng không hợp lệ hoặc CRC sai | Bỏ khung, không phát ACK và chờ DATA về cao trước khi nhận START tiếp theo.                                                                                                                                        |
| TX chờ ACK                                                | Giữ bit cuối tối đa khoảng 8 µs trong lúc chờ cạnh đầu ACK. Giới hạn chờ cạnh đầu là 64 µs với khung tối đa 128 byte hoặc 6 ms với khung lớn hơn. ACK sai độ rộng cũng được tính là lỗi. |

TX chỉ đảo `SEQ` khi nhận ACK hợp lệ. Nếu mất ACK, TX gửi lại khung với cùng `SEQ`. RX xác nhận lại bản gửi trùng nhưng chỉ giao payload một lần.

Sau lỗi đầu tiên, TX chờ 32 µs rồi thử lại. Sau lỗi thứ hai và thứ ba, TX nghỉ một tick FreeRTOS. Từ lỗi thứ tư, TX dùng khoảng chờ cấu hình 50 ms và in `Waiting for link` một lần. Hàm ghi tiếp tục thử đến khi có ACK, nên có thể chờ lâu khi dây bị ngắt. Một lượt START mới cho phép bắt tay lại khi đường truyền phục hồi.

## 4. Cơ chế thích nghi và giới hạn hiệu năng

**Điều chỉnh DDR.** RX bắt đầu ở mức CLK mục tiêu 2,4 MHz với CPU 240 MHz. Lỗi nhận DDR ở START, độ dài hoặc CRC làm RX giảm một mức nếu có thể. Sau 8 khung DDR mới hợp lệ ở mức thấp hơn, RX tăng một mức. Khung trùng được xác nhận lại và bỏ qua khi đếm. Lỗi nhận đặt lại bộ đếm.

**Thử lại sau lỗi burst.** TX gửi lại bằng DDR với cùng `SEQ`. TX chỉ cho phép thử burst trở lại sau 8 khung liên tiếp thành công ngay lần đầu. Nếu một khung phải gửi lại trong thời gian này, TX bắt đầu đếm lại từ đầu.

| Mức CLK mục tiêu (MHz) | Số chu kỳ CPU chờ trước khi lấy mẫu mỗi bit |
| ------------------------: | --------------------------------------------------: |
|                       2,4 |                                                  50 |
|                       2,0 |                                                  60 |
|                       1,5 |                                                  80 |
|                      0,75 |                                                 160 |
|                     0,375 |                                                 320 |

Các mức trên xác định khoảng chờ lấy mẫu trong phần mềm. Chu kỳ CLK thực trên dây còn gồm thời gian truy cập GPIO và thực thi vòng lặp. Chưa có phép đo dạng sóng để xác nhận tần số thực.

- Khoảng thiết lập bit phải đủ cho TX nhận cạnh CLK, cập nhật DATA và RX đọc được mức ổn định. Dây dài hoặc nhiễu có thể làm giảm biên thời gian này.
- Mẫu thử có 79/81 byte hữu ích, tương đương 97,53% số byte của khung. Thời gian bắt tay, chờ lấy mẫu và ACK cũng ảnh hưởng đến goodput.
- Khoảng nghỉ giữa các nhóm byte cho phép xử lý ngắt nhưng làm tăng thời gian truyền khung dài. Gửi lại làm tăng thời gian hoàn thành ngay cả khi payload cuối cùng khớp.

## 5. Phương pháp đo và kết quả thực nghiệm

### 5.1. Đo goodput theo payload

TX lấy mốc bằng `esp_timer_get_time()` ngay trước lần phát START đầu tiên, sau khi đã chuẩn bị khung. TX lấy mốc cuối ngay sau khi chấp nhận ACK. Khoảng đo gồm bắt tay, truyền khung, kiểm tra CRC tại RX, ACK và mọi lần chờ hoặc gửi lại. TX chuẩn bị khung trước mốc đầu và in kết quả sau mốc cuối. Nếu có cảnh báo `Waiting for link` trong lúc thử lại, thời gian in cảnh báo nằm trong khoảng đo.

```text
elapsed_us     = t_end - t_start
goodput_bit/s  = payload_bytes × 8 × 1.000.000 / elapsed_us
```

Mỗi payload được tính một lần dù phải gửi lại. Ứng dụng dùng `gpio_link_get_tx_stats()` và lấy phần nguyên theo bit/s. Mốc `I (271)` ghi thời điểm xuất log tính bằng mili giây từ lúc khởi động. Giá trị dùng để tính goodput là `elapsed_us`.

### 5.2. Kết quả trên bo với payload 79 byte

Đo trên COM22 ở 115200 baud qua 5 lần reset. Mỗi lần khởi động, firmware gửi một khung DDR. Tiền tố SHA-256 của ELF trên cả 5 log là `1c7eb11dd`, khớp bản build đã kiểm tra. Cấu hình dùng CPU 240 MHz và CLK mục tiêu ban đầu 2,4 MHz. Chiều dài hai dây chưa được ghi lại. [Mã nguồn tại thời điểm đo](https://github.com/nguyenvanninh091-dev/HTN/tree/e779811)

| Lần reset | Số byte TX/RX khớp | Thời gian (µs) | Số lần gửi lại | Goodput (bit/s) |
| ---------: | ------------------: | -------------: | -------------: | --------------: |
|          1 |               79/79 |            292 |              0 |       2.164.383 |
|          2 |               79/79 |            292 |              0 |       2.164.383 |
|          3 |               79/79 |            292 |              0 |       2.164.383 |
|          4 |               79/79 |            292 |              0 |       2.164.383 |
|          5 |               79/79 |            292 |              0 |       2.164.383 |

```text
I (271) gpio_clk: BENCHMARK PASS payload_bytes=79 elapsed_us=292, retries=0, goodput=2164383 bit/s
```

Mỗi lượt chuyển được 632 bit hữu ích trong 292 µs. Cả 5 lượt đều khớp từng byte và đạt **2,164 Mbit/s** ở độ phân giải micro giây của bộ đo. Kết quả này mô tả một khung đơn từ START đến ACK. Phép đo liên tục cần tính cả thời gian giữa các khung.

Vì mỗi lần reset chỉ gửi một khung, cả 5 lượt đều bắt đầu với `SEQ=0`. Chưa có kết quả trên bo cho bản driver này với `SEQ=1`, burst, dữ liệu chứa `0x00`, header mở rộng hoặc chuỗi nhiều khung liên tiếp.

### 5.3. Goodput và thích nghi theo chiều dài dây

**Chưa có số liệu.** Khi đo, giữ cùng firmware và payload, ghi chiều dài từng dây, mức CLK mục tiêu, số lần gửi lại và goodput. Thử nhiều khung liên tiếp trong cùng một phiên chạy để quan sát RX giảm và tăng mức CLK. Reset giữa các lượt đo sẽ đưa RX về mức khởi đầu. Log mặc định chưa xuất mức CLK đang dùng. Cần ghi nhận mức do RX chọn hoặc đo dạng sóng khi đánh giá khả năng đổi tốc độ.

| Dây DATA (cm) | Dây CLK (cm) | Payload (byte) | Lượt TX/RX khớp / tổng | Số lần gửi lại | Mức CLK quan sát (MHz) | Goodput (bit/s) |
| -------------: | ------------: | -------------: | :------------------------: | -----------------: | ------------------------ | --------------: |
|                |               |                |                            |                    |                          |                 |

### 5.4. Phục hồi khi mất kết nối

**Chưa có số liệu trên bo.** Để thử, ngắt từng dây trước lượt gửi, chờ TX báo `Waiting for link`, rồi nối lại trong khi TX còn thử. Ghi thời gian từ khi nối lại đến ACK hợp lệ và số bản payload RX giao.

| Tình huống              | Kết quả sau khi nối lại | Thời gian phục hồi | Số payload RX giao |
| ------------------------- | --------------------------- | --------------------: | ------------------: |
| Ngắt rồi nối lại DATA |                             |                       |                     |
| Ngắt rồi nối lại CLK  |                             |                       |                     |

## 6. Kết luận

Với mẫu 79 byte, TX và RX khớp dữ liệu trong cả 5 lượt. Mỗi lượt hoàn thành trong **292 µs** ngay lần gửi đầu, đạt **2,164 Mbit/s**. Kết quả vượt mục tiêu ban đầu 1 Mbit/s và còn dưới mức thử nghiệm 3–4 Mbit/s. Các phép đo tại mục 5.3 và 5.4 còn thiếu để đánh giá ảnh hưởng của chiều dài dây và khả năng phục hồi. [Tài liệu bàn giao](BAN_GIAO.md)
