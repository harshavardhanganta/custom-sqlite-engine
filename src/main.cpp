#include <cstring>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cstdint>
#include <algorithm>
#include <sstream>
#include <map>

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

// Helper to resolve column indices from a CREATE TABLE string
std::vector<int> get_column_indices(const std::string& sql, const std::vector<std::string>& target_cols) {
    size_t open_paren = sql.find('(');
    size_t close_paren = sql.rfind(')');
    if (open_paren == std::string::npos || close_paren == std::string::npos) return {};
    
    std::string cols_str = sql.substr(open_paren + 1, close_paren - open_paren - 1);
    std::vector<std::string> table_columns;
    size_t pos = 0;
    while ((pos = cols_str.find(',')) != std::string::npos) {
        table_columns.push_back(cols_str.substr(0, pos));
        cols_str.erase(0, pos + 1);
    }
    table_columns.push_back(cols_str);

    std::vector<std::string> clean_table_cols;
    for (auto& col : table_columns) {
        col.erase(0, col.find_first_not_of(" \t\n\r"));
        size_t first_space = col.find_first_of(" \t\n\r");
        if (first_space != std::string::npos) {
            clean_table_cols.push_back(col.substr(0, first_space));
        } else {
            clean_table_cols.push_back(col);
        }
    }

    std::vector<int> resolved_indices;
    for (const auto& target : target_cols) {
        int found_idx = -1;
        for (int i = 0; i < clean_table_cols.size(); ++i) {
            if (clean_table_cols[i] == target) {
                found_idx = i;
                break;
            }
        }
        resolved_indices.push_back(found_idx);
    }
    return resolved_indices;
}

// Decodes a single record from the current position in the file
std::vector<std::pair<uint64_t, std::string>> decode_record(std::ifstream& file, const std::vector<uint64_t>& serial_types) {
    std::vector<std::pair<uint64_t, std::string>> values;
    for (uint64_t type : serial_types) {
        uint64_t data_size = 0;
        std::string str_val = "";
        uint64_t int_val = 0;

        if (type >= 13 && type % 2 == 1) {
            data_size = (type - 13) / 2;
            std::vector<char> buf(data_size);
            file.read(buf.data(), data_size);
            str_val = std::string(buf.begin(), buf.end());
        } else if (type >= 12 && type % 2 == 0) {
            data_size = (type - 12) / 2;
            file.seekg((uint64_t)file.tellg() + data_size);
        } else {
            static const int static_sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
            if (type < 10) data_size = static_sizes[type];
            
            if (data_size > 0) {
                std::vector<unsigned char> buf(data_size);
                file.read(reinterpret_cast<char*>(buf.data()), data_size);
                for (uint64_t m = 0; m < data_size; ++m) {
                    int_val = (int_val << 8) | buf[m];
                }
            }
        }
        values.push_back({int_val, str_val});
    }
    return values;
}

// Scans an Index B-Tree to collect RowIDs that match our target filter value
void scan_index_pages(std::ifstream& file, uint32_t page_num, uint32_t page_size, const std::string& target_val, std::vector<uint64_t>& matching_row_ids) {
    uint64_t page_offset = (static_cast<uint64_t>(page_num) - 1) * page_size;
    file.seekg(page_offset);
    
    char type_byte;
    file.read(&type_byte, 1);
    unsigned char page_type = static_cast<unsigned char>(type_byte);

    if (page_type == 0x02) { // Index Interior Node
        file.seekg(page_offset + 3);
        char cells_buf[2];
        file.read(cells_buf, 2);
        unsigned short num_cells = (static_cast<unsigned char>(cells_buf[0]) << 8) | static_cast<unsigned char>(cells_buf[1]);

        file.seekg(page_offset + 8);
        char right_ptr_buf[4];
        file.read(right_ptr_buf, 4);
        uint32_t right_most = ((static_cast<unsigned char>(right_ptr_buf[0]) << 24) | (static_cast<unsigned char>(right_ptr_buf[1]) << 16) | (static_cast<unsigned char>(right_ptr_buf[2]) << 8) | static_cast<unsigned char>(right_ptr_buf[3]));

        file.seekg(page_offset + 12);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2];
            file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        for (unsigned short offset : cell_offsets) {
            file.seekg(page_offset + offset);
            char child_buf[4];
            file.read(child_buf, 4);
            uint32_t child_page = ((static_cast<unsigned char>(child_buf[0]) << 24) | (static_cast<unsigned char>(child_buf[1]) << 16) | (static_cast<unsigned char>(child_buf[2]) << 8) | static_cast<unsigned char>(child_buf[3]));
            
            int varint_bytes = 0;
            read_varint(file, varint_bytes); // payload size
            uint64_t header_start = file.tellg();
            uint64_t header_size = read_varint(file, varint_bytes);
            
            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint(file, varint_bytes));
                parsed += varint_bytes;
            }
            file.seekg(header_start + header_size);
            auto record = decode_record(file, serial_types);
            
            // Basic interior node routing check
            if (!record.empty() && record[0].second >= target_val) {
                scan_index_pages(file, child_page, page_size, target_val, matching_row_ids);
            }
        }
        scan_index_pages(file, right_most, page_size, target_val, matching_row_ids);
    } 
    else if (page_type == 0x0A) { // Index Leaf Node
        file.seekg(page_offset + 3);
        char cells_buf[2];
        file.read(cells_buf, 2);
        unsigned short num_cells = (static_cast<unsigned char>(cells_buf[0]) << 8) | static_cast<unsigned char>(cells_buf[1]);

        file.seekg(page_offset + 8);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2];
            file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        for (unsigned short offset : cell_offsets) {
            file.seekg(page_offset + offset);
            int varint_bytes = 0;
            read_varint(file, varint_bytes); // payload size
            uint64_t header_start = file.tellg();
            uint64_t header_size = read_varint(file, varint_bytes);

            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint(file, varint_bytes));
                parsed += varint_bytes;
            }
            file.seekg(header_start + header_size);
            auto record = decode_record(file, serial_types);
            if (record.size() >= 2 && record[0].second == target_val) {
                matching_row_ids.push_back(record[1].first); // Record[1] is the RowID integer reference
            }
        }
    }
}

// Point lookup function to find a specific row by RowID in a Table B-Tree
bool find_row_by_id(std::ifstream& file, uint32_t page_num, uint32_t page_size, uint64_t target_id, std::vector<std::string>& row_out) {
    uint64_t page_offset = (static_cast<uint64_t>(page_num) - 1) * page_size;
    file.seekg(page_offset);
    char type_byte; file.read(&type_byte, 1);
    unsigned char page_type = static_cast<unsigned char>(type_byte);

    if (page_type == 0x05) { // Table Interior Node
        file.seekg(page_offset + 3);
        char cells_buf[2]; file.read(cells_buf, 2);
        unsigned short num_cells = (static_cast<unsigned char>(cells_buf[0]) << 8) | static_cast<unsigned char>(cells_buf[1]);
        
        file.seekg(page_offset + 8);
        char right_ptr_buf[4]; file.read(right_ptr_buf, 4);
        uint32_t right_most = ((static_cast<unsigned char>(right_ptr_buf[0]) << 24) | (static_cast<unsigned char>(right_ptr_buf[1]) << 16) | (static_cast<unsigned char>(right_ptr_buf[2]) << 8) | static_cast<unsigned char>(right_ptr_buf[3]));

        file.seekg(page_offset + 12);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2]; file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        for (unsigned short offset : cell_offsets) {
            file.seekg(page_offset + offset);
            char child_buf[4]; file.read(child_buf, 4);
            uint32_t child_page = ((static_cast<unsigned char>(child_buf[0]) << 24) | (static_cast<unsigned char>(child_buf[1]) << 16) | (static_cast<unsigned char>(child_buf[2]) << 8) | static_cast<unsigned char>(child_buf[3]));
            int varint_bytes = 0;
            uint64_t k_rowid = read_varint(file, varint_bytes); // Interior key is a RowID split marker
            if (target_id <= k_rowid) {
                return find_row_by_id(file, child_page, page_size, target_id, row_out);
            }
        }
        return find_row_by_id(file, right_most, page_size, target_id, row_out);
    } 
    else if (page_type == 0x0D) { // Table Leaf Node
        file.seekg(page_offset + 3);
        char cells_buf[2]; file.read(cells_buf, 2);
        unsigned short num_cells = (static_cast<unsigned char>(cells_buf[0]) << 8) | static_cast<unsigned char>(cells_buf[1]);

        file.seekg(page_offset + 8);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2]; file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        for (unsigned short offset : cell_offsets) {
            file.seekg(page_offset + offset);
            int varint_bytes = 0;
            read_varint(file, varint_bytes);
            uint64_t row_id = read_varint(file, varint_bytes);
            if (row_id == target_id) {
                uint64_t header_start = file.tellg();
                uint64_t header_size = read_varint(file, varint_bytes);
                std::vector<uint64_t> serial_types;
                uint64_t parsed = varint_bytes;
                while (parsed < header_size) {
                    serial_types.push_back(read_varint(file, varint_bytes));
                    parsed += varint_bytes;
                }
                file.seekg(header_start + header_size);
                auto record = decode_record(file, serial_types);
                for (auto& item : record) {
                    row_out.push_back(item.second.empty() ? std::to_string(item.first) : item.second);
                }
                return true;
            }
        }
    }
    return false;
}

int main(int argc, char* argv[]) {
    std::cout << std::unitbuf; std::cerr << std::unitbuf;
    if (argc != 3) return 1;

    std::string database_file_path = argv[1];
    std::string argument = argv[2];

    std::ifstream database_file(database_file_path, std::ios::binary);
    if (!database_file) return 1;

    database_file.seekg(16);
    char size_buffer[2]; database_file.read(size_buffer, 2);
    unsigned short page_size = (static_cast<unsigned char>(size_buffer[1]) | (static_cast<unsigned char>(size_buffer[0]) << 8));

    database_file.seekg(103);
    char cell_buffer[2]; database_file.read(cell_buffer, 2);
    unsigned short num_cells = (static_cast<unsigned char>(cell_buffer[1]) | (static_cast<unsigned char>(cell_buffer[0]) << 8));

    bool is_select = (argument.rfind("SELECT ", 0) == 0 || argument.rfind("select ", 0) == 0);
    if (is_select) {
        size_t where_pos = argument.find(" WHERE ");
        if (where_pos == std::string::npos) where_pos = argument.find(" where ");
        
        std::string select_from_part = argument.substr(0, where_pos);
        std::string target_table = select_from_part.substr(select_from_part.find_last_of(" ") + 1);
        
        std::string where_clause = argument.substr(where_pos + 7);
        size_t eq_pos = where_clause.find('=');
        std::string where_val = where_clause.substr(eq_pos + 1);
        size_t first_quote = where_val.find('\''), last_quote = where_val.rfind('\'');
        where_val = where_val.substr(first_quote + 1, last_quote - first_quote - 1);

        size_t from_pos = select_from_part.find(" FROM ");
        std::string cols_raw = select_from_part.substr(7, from_pos - 7);
        std::stringstream ss(cols_raw); std::string col; std::vector<std::string> target_cols;
        while (std::getline(ss, col, ',')) {
            col.erase(0, col.find_first_not_of(" \t")); col.erase(col.find_last_not_of(" \t") + 1);
            target_cols.push_back(col);
        }

        // Gather table rootpage and index rootpage details from Schema
        database_file.seekg(108);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < num_cells; ++i) {
            char ptr_buf[2]; database_file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        uint64_t table_rootpage = 0;
        uint64_t index_rootpage = 0;
        std::string table_sql = "";

        for (unsigned short offset : cell_offsets) {
            database_file.seekg(offset);
            int varint_bytes = 0;
            read_varint(database_file, varint_bytes); read_varint(database_file, varint_bytes); 
            uint64_t header_start = database_file.tellg();
            uint64_t header_size = read_varint(database_file, varint_bytes);
            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint(database_file, varint_bytes));
                parsed += varint_bytes;
            }
            database_file.seekg(header_start + header_size);
            auto record = decode_record(database_file, serial_types);
            
            std::string type = record[0].second;
            std::string name = record[1].second;
            std::string tbl_name = record[2].second;
            uint64_t rootpage = record[3].first;

            if (type == "table" && tbl_name == target_table) {
                table_rootpage = rootpage;
                table_sql = record[4].second;
            } else if (type == "index" && tbl_name == target_table) {
                index_rootpage = rootpage;
            }
        }

        std::vector<int> target_col_indices = get_column_indices(table_sql, target_cols);
        std::vector<uint64_t> matching_row_ids;

        // Perform fast Index B-Tree Scan
        scan_index_pages(database_file, index_rootpage, page_size, where_val, matching_row_ids);

        // Perform target Point Lookups on the matching RowIDs
        for (uint64_t r_id : matching_row_ids) {
            std::vector<std::string> row_values;
            if (find_row_by_id(database_file, table_rootpage, page_size, r_id, row_values)) {
                for (size_t c = 0; c < target_col_indices.size(); ++c) {
                    int idx = target_col_indices[c];
                    if (target_cols[c] == "id") std::cout << r_id;
                    else if (idx >= 0 && idx < row_values.size()) std::cout << row_values[idx];
                    
                    if (c < target_col_indices.size() - 1) std::cout << "|";
                }
                std::cout << std::endl;
            }
        }
    }
    return 0;
}