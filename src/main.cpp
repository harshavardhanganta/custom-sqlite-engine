#include <cstring>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>

// Helper function to read a SQLite variable-length integer (varint)
uint64_t read_varint(std::ifstream& file, int& bytes_read) {
    uint64_t value = 0;
    bytes_read = 0;
    while (bytes_read < 9) {
        char b;
        file.read(&b, 1);
        bytes_read++;
        unsigned char byte = static_cast<unsigned char>(b);
        
        // Append the lower 7 bits
        value = (value << 7) | (byte & 0x7F);
        
        // If the top bit is 0, this is the last byte of the varint
        if ((byte & 0x80) == 0) {
            break;
        }
    }
    return value;
}

int main(int argc, char* argv[]) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    if (argc != 3) {
        std::cerr << "Expected two arguments" << std::endl;
        return 1;
    }

    std::string database_file_path = argv[1];
    std::string command = argv[2];

    std::ifstream database_file(database_file_path, std::ios::binary);
    if (!database_file) {
        std::cerr << "Failed to open the database file" << std::endl;
        return 1;
    }

    // 1. Always Parse Page Size first (Bytes 16-17)
    database_file.seekg(16);
    char size_buffer[2];
    database_file.read(size_buffer, 2);
    unsigned short page_size = (static_cast<unsigned char>(size_buffer[1]) | 
                               (static_cast<unsigned char>(size_buffer[0]) << 8));

    // 2. Extract Number of Cells (Bytes 103-104)
    database_file.seekg(103);
    char cell_buffer[2];
    database_file.read(cell_buffer, 2);
    unsigned short num_cells = (static_cast<unsigned char>(cell_buffer[1]) | 
                               (static_cast<unsigned char>(cell_buffer[0]) << 8));

    if (command == ".dbinfo") {
        std::cout << "database page size: " << page_size << std::endl;
        std::cout << "number of tables: " << num_cells << std::endl;
    } 
    else if (command == ".tables") {
        // 3. Read Cell Pointer Array (Starts at byte 108)
        database_file.seekg(108);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2];
            database_file.read(ptr_buf, 2);
            unsigned short offset = (static_cast<unsigned char>(ptr_buf[1]) | 
                                    (static_cast<unsigned char>(ptr_buf[0]) << 8));
            cell_offsets.push_back(offset);
        }

        std::vector<std::string> table_names;

        // 4. Parse each cell
        for (unsigned short offset : cell_offsets) {
            database_file.seekg(offset);

            int varint_bytes = 0;
            // Read Record Size (Payload size)
            uint64_t record_size = read_varint(database_file, varint_bytes);
            // Read Row ID (safe to ignore, but must be skipped)
            uint64_t row_id = read_varint(database_file, varint_bytes);

            // Record Header starts here
            uint64_t header_start_pos = database_file.tellg();
            uint64_t header_size = read_varint(database_file, varint_bytes);

            // Parse Serial Types for columns
            std::vector<uint64_t> serial_types;
            uint64_t bytes_parsed_in_header = varint_bytes;
            
            while (bytes_parsed_in_header < header_size) {
                uint64_t serial_type = read_varint(database_file, varint_bytes);
                serial_types.push_back(serial_type);
                bytes_parsed_in_header += varint_bytes;
            }

            // Move pointer to the start of the Record Body
            database_file.seekg(header_start_pos + header_size);

            // Calculate sizes and offsets for body data
            // column 0: type, column 1: name, column 2: tbl_name
            std::string tbl_name = "";
            
            for (size_t i = 0; i < serial_types.size(); ++i) {
                uint64_t type = serial_types[i];
                uint64_t data_size = 0;

                if (type >= 13 && type % 2 == 1) {
                    data_size = (type - 13) / 2; // String type size calculation
                } else if (type >= 12 && type % 2 == 0) {
                    data_size = (type - 12) / 2; // BLOB type size calculation
                } else {
                    // Primitive sizes (integers/floats)
                    static const int static_sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
                    if (type < 10) data_size = static_sizes[type];
                }

                if (i == 2) { // Column index 2 is tbl_name
                    std::vector<char> name_buf(data_size);
                    database_file.read(name_buf.data(), data_size);
                    tbl_name = std::string(name_buf.begin(), name_buf.end());
                    break; // Found what we need, can skip the remaining columns
                } else {
                    // Skip data for columns we don't care about right now
                    database_file.seekg((uint64_t)database_file.tellg() + data_size);
                }
            }

            if (!tbl_name.empty()) {
                table_names.push_back(tbl_name);
            }
        }

        // 5. Output the names separated by space
        for (size_t i = 0; i < table_names.size(); ++i) {
            std::cout << table_names[i];
            if (i < table_names.size() - 1) {
                std::cout << " ";
            }
        }
        std::cout << std::endl;
    }

    return 0;
}