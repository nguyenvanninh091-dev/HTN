
1. Mô tả bài toán
   Thiết kế và triển khai một giao diện truyền thông giữa hai task (Tx Task và Rx Task) hoạt động trên hai nhân CPU của cùng một bo mạch ESP32. Dữ liệu được truyền nhận thông qua các chân GPIO kết nối bằng dây dẫn vật lý bên ngoài. Hướng tới hai mục tiêu:
   High throughput: Tối đa hóa tốc độ truyền dữ liệu hữu ích, đồng thời đảm bảo tính toàn vẹn của dữ liệu.
   Channel adaptability: Có khả năng tự thích nghi với sự thay đổi của điều kiện vật lý đường truyền, đặc biệt là độ dài dây dẫn.
2. Ràng buộc thiết kế
   Sử dụng 01 bo mạch ESP32-WROOM-32, lập trình trên ESP-IDF.
   Tạo Tx Task và Rx Task cho việc truyền/nhận.
   Sử dụng tối đa 02 dây tín hiệu, chức năng của mỗi dây do nhóm sinh viên tự quyết định.
   Không sử dụng các peripheral truyền thông chuyên dụng như UART, SPI, I2C, I2S.
   Không sử dụng IC hoặc linh kiện điện tử bổ sung trên đường truyền.
3. Yêu cầu thực hiện
   Thiết kế: Tự xây dựng cơ chế biểu diễn dữ liệu, đồng bộ, lấy mẫu và tổ chức quá trình truyền nhận.
   Tính chính xác: Truyền nhận được dữ liệu nhị phân bất kỳ, đảm bảo đúng nội dung, kích thước và thứ tự.
   Tối ưu: Phân tích các yếu tố giới hạn hiệu năng và tìm cách tối đa hóa goodput.
   Thích nghi: Tự đánh giá điều kiện đường truyền và lựa chọn cấu hình truyền thông phù hợp mà không biết trước độ dài dây dẫn, không cần sự can thiệp của người dùng.
   Xử lý lỗi: Phát hiện tình trạng truyền nhận không thành công, xử lý timeout và có khả năng hoạt động trở lại khi kết nối được khôi phục.
4. Sản phẩm cần nộp
   Mã nguồn và hướng dẫn triển khai.
   Tài liệu mô tả thiết kế giao thức và cơ chế thích nghi.
   Báo cáo kết quả thực nghiệm: tính chính xác, goodput theo độ dài dây dẫn và phân tích các yếu tố ảnh hưởng.
   Demo và bảo vệ trực tiếp.
