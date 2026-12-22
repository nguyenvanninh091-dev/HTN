# Báo cáo thiết kế giao tiếp GPIO giữa hai nhân ESP32

**Kết quả bản bàn giao** — Với CLK cấu hình 3 MHz, ba lần khởi động đều truyền đúng 79/79 byte và đạt **2.065.359 bit/s** cho một lần ghi. Chưa có phép đo tần số CLK vật lý trên chính bản này. [Hướng dẫn chạy và kiểm tra](BAN_GIAO.md)

## 1. Bài toán và phạm vi

Thiết kế giao tiếp giữa hai task chạy trên hai nhân của cùng một ESP32-WROOM-32. Payload phải đi qua tối đa hai dây GPIO bên ngoài. Mục tiêu là tăng tốc độ truyền dữ liệu hữu ích, bảo toàn nội dung, kích thước và thứ tự, đồng thời thích nghi khi điều kiện đường truyền thay đổi.

| Yêu cầu | Cách thực hiện và mức kiểm chứng |
| --- | --- |
| Một bo, hai task, hai dây | ESP-IDF, task chính trên Core 0 gửi, task RX trên Core 1 nhận. Hai dây trực tiếp, không thêm linh kiện. |
| Không dùng ngoại vi truyền thông cho liên kết | Đọc và ghi thanh ghi GPIO bằng CPU. USB UART chỉ dùng nạp chương trình và đọc log. |
| Dữ liệu nhị phân | Truyền theo độ dài, mỗi khung mang 1–2.048 byte. Bản cuối trên bo đã thử chuỗi 79 byte. |
| Xử lý lỗi | CRC-8, kiểm tra độ dài, timeout, ACK theo SEQ, gửi lại và loại bản trùng. Chưa đo phục hồi sau khi rút dây trên bản cuối. |
| Tự thích nghi với kênh | **Chưa đáp ứng đầy đủ.** Driver điều chỉnh thời gian chờ giữa các lần gửi lại nhưng giữ nguyên CLK. Chưa tự chọn tốc độ theo chất lượng đường truyền. |

## 2. Kiến trúc

| Dây | Ngõ ra | Ngõ vào | Vai trò |
| --- | --- | --- | --- |
| DATA | GPIO4, Core 0 | GPIO19, Core 1 | START và khung dữ liệu |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0 | READY, xung yêu cầu từng bit và ACK |

Dữ liệu ứng dụng đi một chiều từ TX đến RX. RX điều khiển nhịp truyền và trả xác nhận qua cùng dây CLK. Hai chân ra hoạt động ở chế độ output, hai chân vào bật kéo lên nội. Khi rảnh, cả hai dây ở mức cao.

[Ứng dụng](main/main.c) cấu hình chân, tạo task và đo thời gian. [Lớp giao thức](components/gpio_link/gpio_link.c) quản lý khung và xác nhận. [Lớp GPIO](components/gpio_link/gpio_phy.c) phát cạnh, lấy mẫu và kiểm tra thời gian. Hai task dùng thông báo FreeRTOS để phối hợp lúc khởi động và khi in kết quả. Payload đi qua GPIO.

## 3. Khung truyền và đồng bộ

### 3.1. Biểu diễn dữ liệu

Mỗi byte truyền từ bit thấp đến bit cao (LSB trước). Bit 7 của byte đầu là SEQ. Bảy bit còn lại chứa độ dài hoặc giá trị 0 để báo độ dài mở rộng.

| Payload | Cấu trúc theo thứ tự truyền | Phụ phí |
| --- | --- | ---: |
| 1–127 byte | `[SEQ + LEN7] [DATA] [CRC8]` | 2 byte |
| 128–2.048 byte | `[SEQ + 0] [LEN thấp] [LEN cao] [DATA] [CRC8]` | 4 byte |

CRC tính bằng `esp_rom_crc8_le(0, frame, end)` trên toàn bộ header và payload. Byte `0x00` bên trong payload vẫn là dữ liệu hữu ích. Độ dài xác định điểm kết thúc khung nên không cần byte STOP. START, READY và ACK là các chuyển mức riêng.

Với 79 byte, header đầu tiên là `0x4F` khi SEQ bằng 0, tiếp theo là `0xCF` khi SEQ bằng 1. Mỗi khung dài 81 byte, cần 648 cạnh dữ liệu. Tỷ lệ payload trong khung là 79/81 ≈ 97,53%, chưa tính thời gian đồng bộ, ACK và gửi lại.

### 3.2. Lưu đồ truyền và nhận

```mermaid
flowchart TD
    A["TX đóng khung và tính CRC-8"] --> B["TX kéo DATA thấp để yêu cầu gửi"]
    B --> C{"Bắt tay READY thành công?"}
    C -->|Không| R["TX chờ rồi gửi lại cùng SEQ"]
    R --> B
    C -->|Có| D["RX đảo CLK, TX đặt DATA, RX chờ rồi lấy mẫu"]
    D --> E{"Độ dài hợp lệ và CRC đúng?"}
    E -->|Không| F["RX bỏ khung, không ACK"]
    F --> R
    E -->|Có| G["RX phát ACK theo SEQ"]
    G --> H{"SEQ mới?"}
    H -->|Có| I["RX giao payload một lần"]
    H -->|Không| J["RX bỏ bản trùng"]
    G --> K{"TX nhận ACK hợp lệ?"}
    K -->|Không| R
    K -->|Có| L["TX đảo SEQ và hoàn tất lần ghi"]
```

1. RX thăm dò DATA trong khoảng 1 ms. Nếu chưa có START, RX chờ ngắt cạnh xuống. Khi TX kéo DATA thấp, RX kéo CLK thấp để trả READY. TX đưa DATA lên cao, RX đưa CLK lên cao và chờ 1 µs trước cạnh đầu.
2. RX tạo cạnh xuống cho bit đầu rồi luân phiên cạnh lên và xuống. TX chờ đúng mức CLK và đặt bit tương ứng trên DATA. RX chờ rồi đọc thanh ghi đầu vào. Cả hai cạnh đều mang dữ liệu (DDR).
3. RX ghép đủ tám bit trước khi chuyển byte. Hai bên tạm che ngắt trong đoạn xử lý nhạy thời gian. Sau mỗi 128 byte nếu còn dữ liệu, hai bên cho phép xử lý ngắt và RX dành khoảng nghỉ 64 µs.
4. RX kiểm tra khung, phát ACK mức thấp dài 2 µs với SEQ 0 hoặc 4 µs với SEQ 1. TX chấp nhận sai lệch độ rộng tối đa ±0,5 µs. RX xác nhận cả khung trùng để TX có thể hoàn tất nếu ACK trước bị mất.

### 3.3. Timeout và phục hồi

| Tình huống | Xử lý |
| --- | --- |
| Không thấy READY | TX chờ CLK xuống tối đa 320 µs, sau đó chờ CLK trở lại cao tối đa 40 µs. RX chờ DATA trở lại cao tối đa 320 µs. |
| Thiếu cạnh CLK | TX dùng hạn chờ tính từ đầu byte, 256 µs cho byte đầu mỗi nhóm 128 byte và 64 µs cho các byte khác. |
| Sai độ dài hoặc CRC | RX không giao dữ liệu, không phát ACK và chờ DATA trở về mức cao. |
| Chờ ACK | TX chờ nhanh 8 µs rồi chuyển sang chờ dài. Tổng hạn chờ bắt đầu ACK là 64 µs với khung tối đa 128 byte, 6 ms với khung lớn hơn. |
| Thử gửi thất bại | TX giữ nguyên khung và SEQ. Lần đầu chờ 32 µs, lần 2–3 chờ một tick, từ lần 4 chờ 50 ms mỗi lần. |

Một lần thử có timeout nhưng `gpio_link_write()` không có hạn chờ tổng. Khi dây đứt, hàm có thể chờ vô hạn. Sau khi nối lại, lần thử tiếp theo có thể thành công nếu timing phù hợp. CRC-8 không bảo đảm phát hiện mọi mẫu lỗi. SEQ một bit phù hợp với cơ chế chỉ có một khung đang chờ ACK.

## 4. Phương pháp đo

Bản bàn giao dùng `esp_timer_get_time()` ngay trước và sau `gpio_link_write()`. Thời gian đo gồm đóng khung, tính CRC, truyền, chờ ACK và mọi lần gửi lại. TX in dữ liệu trước khi đo. Việc chờ RX in xong và in goodput diễn ra sau mốc kết thúc. UART chỉ hiển thị kết quả.

```text
goodput (bit/s) = floor(số byte payload gửi thành công × 8 × 1.000.000 / thời gian ghi tính bằng µs)
```

Mỗi payload chỉ được tính một lần. Header, CRC, ACK và bản gửi lại không cộng vào tử số. Bản demo dùng `sizeof(data) - 1` để bỏ ký tự kết thúc chuỗi C. Khi gửi nhị phân, ứng dụng phải cung cấp đúng số byte cần truyền.

## 5. Kết quả thực nghiệm

### 5.1. Firmware bàn giao, một khung mỗi lần khởi động

ESP32-WROOM-32, ESP-IDF 6.0.1, CPU 240 MHz, ELF có tiền tố SHA-256 `4c4bff136`. Đã đối chiếu riêng các byte hex TX và RX với chuỗi gốc trên COM22.

| Lần khởi động | TX khớp mẫu | RX khớp mẫu | Thời gian suy ra (µs) | Goodput (bit/s) |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 79/79 | 79/79 | 306 | 2.065.359 |
| 2 | 79/79 | 79/79 | 306 | 2.065.359 |
| 3 | 79/79 | 79/79 | 306 | 2.065.359 |

Thời gian 306 µs được suy ra từ 632 bit và giá trị goodput nguyên. Log cuối không hiển thị số lần gửi lại nên không thể kết luận cả ba khung đều thành công ngay lần đầu. Mỗi lần reset bắt đầu lại với SEQ 0.

### 5.2. Dữ liệu tham khảo từ bản thử 1.000 khung

Bản thử trước khi dọn code đánh số khung bằng hai byte đầu của payload 79 byte và có bộ đếm lỗi. Goodput toàn đợt dùng tổng thời gian gửi liên tục 1.000 khung, bao gồm khoảng cách giữa các lần ghi. Đây là phép đo khác mục 5.1.

| CLK cấu hình | Goodput toàn đợt | Quan sát |
| ---: | ---: | --- |
| 2,0 MHz | 1,874 Mbit/s | Lượt đo đối chiếu dạng sóng, không gửi lại |
| 2,2 MHz | 1,874 Mbit/s | Ba lượt đều đúng, không gửi lại |
| 3,0 MHz | 2,093 Mbit/s | Ba lượt đều đúng, không gửi lại |
| 3,5 MHz | — | 100 lỗi CRC, chưa hoàn thành khung đầu |
| 4,0 MHz | — | 100 lỗi CRC, chưa hoàn thành khung đầu |

Trong lượt bắt sóng 3 MHz của bản thử (ELF `2363e43f8`), PulseView thu 50 triệu mẫu ở 24 MS/s. D0 là DATA và D1 là CLK trên bản ghi. Giải mã độc lập cho kết quả đúng 1.000 header, 1.000 payload và 1.000 CRC. Cả 30 ACK bắt đầu muộn hơn 8 µs đều được TX nhận hợp lệ.

| Đại lượng trên dạng sóng bản thử | Giá trị |
| --- | ---: |
| Thời gian trung bình từ cạnh dữ liệu đầu đến cạnh cuối | 282,87 µs |
| CLK trung bình khi truyền khung, tính bằng 647 khoảng cạnh chia cho hai lần thời gian trên | 1,144 MHz |
| Khoảng cạnh trung bình trong byte / qua ranh giới byte | 403,45 / 676,39 ns |
| Độ trễ từ cạnh CLK đến khi DATA đổi mức, trung bình / lớn nhất quan sát | 152,8 / 208,33 ns |
| Độ rộng ACK trung bình cho SEQ 0 / SEQ 1 | 2,012 / 4,001 µs |

### 5.3. Yếu tố giới hạn tốc độ

Ở 240 MHz, cấu hình CLK 3 MHz đặt ngưỡng chờ lấy mẫu bằng 40 chu kỳ CPU, khoảng 166,7 ns. Một khoảng cạnh còn gồm đọc ghi GPIO, kiểm tra vòng lặp và ghép bit. Vì vậy tần số CLK trên dây thấp hơn giá trị cấu hình. Tại ranh giới byte, RX cần chốt dữ liệu và TX phải chuẩn bị byte tiếp theo.

Tăng CLK làm giảm thời gian chờ. Các lỗi CRC ở 3,5 và 4 MHz phù hợp với khả năng RX lấy mẫu quá sớm. Máy phân tích logic có độ phân giải khoảng 41,7 ns và không quan sát được lệnh đọc GPIO bên trong CPU, nên chưa xác định được nguyên nhân duy nhất. Kết quả 3 MHz chỉ áp dụng cho điều kiện thử đã ghi nhận.

### 5.4. Chiều dài dây và phục hồi

**Chưa có số liệu đối chứng trên cùng bản bàn giao.** Đã có quan sát nhận đúng khi thay dây khoảng 40 cm và 90 cm trong quá trình phát triển. Chưa gắn được từng lượt đo của bản cuối với chiều dài xác nhận của cả hai dây.

| Chiều dài danh nghĩa | Số lượt | Số lượt đúng | Goodput trung bình (bit/s) |
| --- | ---: | ---: | ---: |
| 40 cm | | | |
| 90 cm | | | |

**Chưa đo thời gian phục hồi trên bo.** Quy trình đo lặp lại được mô tả trong [tài liệu bàn giao](BAN_GIAO.md).

| Tình huống | Dữ liệu sau khi nối lại | Thời gian đến ACK hợp lệ | Số lần giao payload |
| --- | --- | ---: | ---: |
| Ngắt rồi nối lại DATA | | | |
| Ngắt rồi nối lại CLK | | | |

## 6. Kết luận

Chọn CLK cấu hình cố định 3 MHz vì mức này cho goodput cao nhất trong các lượt so sánh hoàn tất ở mục 5.2. Bản bàn giao đạt khoảng **2,065 Mbit/s** với một khung 79 byte. Để đánh giá đầy đủ yêu cầu thích nghi, cần bổ sung lựa chọn timing tự động và thực nghiệm có kiểm soát theo chiều dài dây.
