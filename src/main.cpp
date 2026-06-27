#include <cstring>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cstdint>
#include <algorithm>

// Helper function to read a SQLite variable-length integer (varint)
uint64_t read_varint(std::ifstream& file, int& bytes_read) {
    uint64_t value = 0;
    bytes_read = 0;
    while (bytes_read < 9) {
        char b;
        file.read(&b, 1);
        bytes_read++;
        unsigned char byte = static_cast<unsigned char>(b);
        
        value = (value << 7) | (byte & 0x7F);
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
    std::string argument = argv[2];

    std::ifstream database_file(database_file_path, std::ios::binary);
    if (!database_file) {
        std::cerr << "Failed to open the database file" << std::endl;
        return 1;
    }

    // Parse Page Size (Bytes 16-17)
    database_file.seekg(16);
    char size_buffer[2];
    database_file.read(size_buffer, 2);
    unsigned short page_size = (static_cast<unsigned char>(size_buffer[1]) | 
                               (static_cast<unsigned char>(size_buffer[0]) << 8));

    // Extract Number of Cells on Page 1 (Bytes 103-104)
    database_file.seekg(103);
    char cell_buffer[2];
    database_file.read(cell_buffer, 2);
    unsigned short num_cells = (static_cast<unsigned char>(cell_buffer[1]) | 
                               (static_cast<unsigned char>(cell_buffer[0]) << 8));

    if (argument == ".dbinfo") {
        std::cout << "database page size: " << page_size << std::endl;
        std::cout << "number of tables: " << num_cells << std::endl;
    } 
    else if (argument == ".tables") {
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
        for (unsigned short offset : cell_offsets) {
            database_file.seekg(offset);
            int varint_bytes = 0;
            read_varint(database_file, varint_bytes); // record_size
            read_varint(database_file, varint_bytes); // row_id

            uint64_t header_start_pos = database_file.tellg();
            uint64_t header_size = read_varint(database_file, varint_bytes);

            std::vector<uint64_t> serial_types;
            uint64_t bytes_parsed_in_header = varint_bytes;
            while (bytes_parsed_in_header < header_size) {
                serial_types.push_back(read_varint(database_file, varint_bytes));
                bytes_parsed_in_header += varint_bytes;
            }

            database_file.seekg(header_start_pos + header_size);
            std::string tbl_name = "";
            for (size_t i = 0; i < serial_types.size(); ++i) {
                uint64_t type = serial_types[i];
                uint64_t data_size = 0;
                if (type >= 13 && type % 2 == 1) data_size = (type - 13) / 2;
                else if (type >= 12 && type % 2 == 0) data_size = (type - 12) / 2;
                else {
                    static const int static_sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
                    if (type < 10) data_size = static_sizes[type];
                }

                if (i == 2) {
                    std::vector<char> name_buf(data_size);
                    database_file.read(name_buf.data(), data_size);
                    tbl_name = std::string(name_buf.begin(), name_buf.end());
                    break; 
                } else {
                    database_file.seekg((uint64_t)database_file.tellg() + data_size);
                }
            }
            if (!tbl_name.empty() && tbl_name.rfind("sqlite_", 0) != 0) {
                table_names.push_back(tbl_name);
            }
        }

        for (size_t i = 0; i < table_names.size(); ++i) {
            std::cout << table_names[i] << (i < table_names.size() - 1 ? " " : "");
        }
        std::cout << std::endl;
    }
    else if (argument.rfind("SELECT COUNT(*)", 0) == 0 || argument.rfind("select count(*)", 0) == 0) {
        // Simple SQL processing: Split by space to fetch target table name
        std::string target_table = argument.substr(argument.find_last_of(" ") + 1);
        
        // Read Cell Pointers from Schema Page (Page 1)
        database_file.seekg(108);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2];
            database_file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        uint64_t target_rootpage = 0;

        // Search schema records for the matching table
        for (unsigned short offset : cell_offsets) {
            database_file.seekg(offset);
            int varint_bytes = 0;
            read_varint(database_file, varint_bytes); // record_size
            read_varint(database_file, varint_bytes); // row_id

            uint64_t header_start_pos = database_file.tellg();
            uint64_t header_size = read_varint(database_file, varint_bytes);

            std::vector<uint64_t> serial_types;
            uint64_t bytes_parsed_in_header = varint_bytes;
            while (bytes_parsed_in_header < header_size) {
                serial_types.push_back(read_varint(database_file, varint_bytes));
                bytes_parsed_in_header += varint_bytes;
            }

            database_file.seekg(header_start_pos + header_size);
            std::string tbl_name = "";
            uint64_t rootpage = 0;

            for (size_t i = 0; i < serial_types.size(); ++i) {
                uint64_t type = serial_types[i];
                uint64_t data_size = 0;
                if (type >= 13 && type % 2 == 1) data_size = (type - 13) / 2;
                else if (type >= 12 && type % 2 == 0) data_size = (type - 12) / 2;
                else {
                    static const int static_sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
                    if (type < 10) data_size = static_sizes[type];
                }

                if (i == 2) { // tbl_name
                    std::vector<char> name_buf(data_size);
                    database_file.read(name_buf.data(), data_size);
                    tbl_name = std::string(name_buf.begin(), name_buf.end());
                } else if (i == 3) { // rootpage integer
                    if (type == 1) { // 1 byte integer
                        char b; database_file.read(&b, 1);
                        rootpage = static_cast<unsigned char>(b);
                    } else if (type == 2) { // 2 bytes big-endian
                        char b[2]; database_file.read(b, 2);
                        rootpage = (static_cast<unsigned char>(b[0]) << 8) | static_cast<unsigned char>(b[1]);
                    } else {
                        database_file.seekg((uint64_t)database_file.tellg() + data_size);
                    }
                } else {
                    database_file.seekg((uint64_t)database_file.tellg() + data_size);
                }
            }

            if (tbl_name == target_table) {
                target_rootpage = rootpage;
                break;
            }
        }

        if (target_rootpage > 0) {
            // Jump directly to the table's root page
            uint64_t page_offset = (target_rootpage - 1) * page_size;
            
            // Read row count from the 8-byte Table B-Tree Leaf Page Header (bytes 3 & 4)
            database_file.seekg(page_offset + 3);
            char rows_buf[2];
            database_file.read(rows_buf, 2);
            unsigned short row_count = (static_cast<unsigned char>(rows_buf[0]) << 8) | static_cast<unsigned char>(rows_buf[1]);
            
            std::cout << row_count << std::endl;
        } else {
            std::cerr << "Table not found." << std::endl;
            return 1;
        }
    }

    return 0;
}