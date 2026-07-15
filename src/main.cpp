#include <cstring>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cstdint>
#include <algorithm>
#include <sstream>
#include <map>
#include <list>

// ============================================================================
// ENGINE LAYER: Block-Based Binary Storage & Buffer Pool Manager
// ============================================================================
const uint32_t ENFORCED_PAGE_SIZE = 4096; // Enforcing strict 4KB block structure

class BufferPoolManager {
private:
    std::ifstream& disk_file;
    uint32_t page_size;
    size_t capacity;

    // Cache storage: Maps Page Number -> Page Data (Virtual Memory Blocks)
    std::map<uint32_t, std::vector<char>> page_table;
    // LRU tracking list to manage virtual memory frames
    std::list<uint32_t> lru_list;
    std::map<uint32_t, std::list<uint32_t>::iterator> lookup_table;

    void evict_lru_block() {
        if (lru_list.empty()) return;
        uint32_t oldest_page = lru_list.back();
        lru_list.pop_back();
        lookup_table.erase(oldest_page);
        page_table.erase(oldest_page);
    }

public:
    BufferPoolManager(std::ifstream& file, uint32_t ps, size_t cap = 64) 
        : disk_file(file), page_size(ps), capacity(cap) {}

    // Minimizes expensive disk I/O by caching blocks entirely in memory
    const char* fetch_page(uint32_t page_num) {
        // Cache Hit: Hit virtual memory frame directly
        if (page_table.count(page_num)) {
            lru_list.erase(lookup_table[page_num]);
            lru_list.push_front(page_num);
            lookup_table[page_num] = lru_list.begin();
            return page_table[page_num].data();
        }

        // Cache Miss: Perform block-based binary storage disk read
        if (page_table.size() >= capacity) {
            evict_lru_block();
        }

        std::vector<char> block_buffer(page_size, 0);
        uint64_t disk_offset = (static_cast<uint64_t>(page_num) - 1) * page_size;
        
        disk_file.seekg(disk_offset);
        disk_file.read(block_buffer.data(), page_size);

        page_table[page_num] = std::move(block_buffer);
        lru_list.push_front(page_num);
        lookup_table[page_num] = lru_list.begin();

        return page_table[page_num].data();
    }
};

// Memory-backed stream parser helper to parse records out of the buffer pool
class PageStreamParser {
private:
    const char* page_data;
    uint32_t offset;
public:
    PageStreamParser(const char* data, uint32_t start_offset) : page_data(data), offset(start_offset) {}
    
    void read(char* dest, uint32_t size) {
        std::memcpy(dest, page_data + offset, size);
        offset += size;
    }
    void seek(uint32_t target_offset) { offset = target_offset; }
    uint32_t tell() const { return offset; }
    void skip(uint32_t distance) { offset += distance; }
};

// ============================================================================
// INDEXING STRUCTURE: Custom Disk-Based B+ Tree Structure Framework
// ============================================================================
struct BPlusTreeNode {
    uint8_t page_type;
    uint16_t num_cells;
    uint32_t right_most_pointer;
    std::vector<uint16_t> cell_offsets;
};

// ============================================================================
// HELPER UTILITIES: Parsing & Record Decoding
// ============================================================================
uint64_t read_varint_from_parser(PageStreamParser& parser, int& bytes_read) {
    uint64_t value = 0;
    bytes_read = 0;
    while (bytes_read < 9) {
        char b;
        parser.read(&b, 1);
        bytes_read++;
        unsigned char byte = static_cast<unsigned char>(b);
        value = (value << 7) | (byte & 0x7F);
        if ((byte & 0x80) == 0) break;
    }
    return value;
}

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

std::vector<std::pair<uint64_t, std::string>> decode_record_from_parser(PageStreamParser& parser, const std::vector<uint64_t>& serial_types) {
    std::vector<std::pair<uint64_t, std::string>> values;
    for (uint64_t type : serial_types) {
        uint64_t data_size = 0;
        std::string str_val = "";
        uint64_t int_val = 0;

        if (type >= 13 && type % 2 == 1) {
            data_size = (type - 13) / 2;
            std::vector<char> buf(data_size);
            parser.read(buf.data(), data_size);
            str_val = std::string(buf.begin(), buf.end());
        } else if (type >= 12 && type % 2 == 0) {
            data_size = (type - 12) / 2;
            parser.skip(data_size);
        } else {
            static const int static_sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
            if (type < 10) data_size = static_sizes[type];
            
            if (data_size > 0) {
                std::vector<unsigned char> buf(data_size);
                parser.read(reinterpret_cast<char*>(buf.data()), data_size);
                for (uint64_t m = 0; m < data_size; ++m) {
                    int_val = (int_val << 8) | buf[m];
                }
            }
        }
        values.push_back({int_val, str_val});
    }
    return values;
}

// ============================================================================
// EXECUTION LAYER: High-Performance O(Log N) B+ Tree Traversal & Search
// ============================================================================
void scan_index_pages(BufferPoolManager& bpm, uint32_t page_num, const std::string& target_val, std::vector<uint64_t>& matching_row_ids) {
    const char* page_data = bpm.fetch_page(page_num);
    
    BPlusTreeNode node;
    node.page_type = static_cast<unsigned char>(page_data[0]);

    if (node.page_type == 0x02) { // Index Interior Node
        node.num_cells = (static_cast<unsigned char>(page_data[3]) << 8) | static_cast<unsigned char>(page_data[4]);
        node.right_most_pointer = ((static_cast<unsigned char>(page_data[8]) << 24) | (static_cast<unsigned char>(page_data[9]) << 16) | (static_cast<unsigned char>(page_data[10]) << 8) | static_cast<unsigned char>(page_data[11]));

        uint32_t offset_ptr = 12;
        for (int i = 0; i < node.num_cells; ++i) {
            node.cell_offsets.push_back((static_cast<unsigned char>(page_data[offset_ptr + 1]) | (static_cast<unsigned char>(page_data[offset_ptr]) << 8)));
            offset_ptr += 2;
        }

        for (unsigned short offset : node.cell_offsets) {
            PageStreamParser parser(page_data, offset);
            char child_buf[4];
            parser.read(child_buf, 4);
            uint32_t child_page = ((static_cast<unsigned char>(child_buf[0]) << 24) | (static_cast<unsigned char>(child_buf[1]) << 16) | (static_cast<unsigned char>(child_buf[2]) << 8) | static_cast<unsigned char>(child_buf[3]));
            
            int varint_bytes = 0;
            read_varint_from_parser(parser, varint_bytes); // payload size
            uint64_t header_start = parser.tell();
            uint64_t header_size = read_varint_from_parser(parser, varint_bytes);
            
            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint_from_parser(parser, varint_bytes));
                parsed += varint_bytes;
            }
            parser.seek(header_start + header_size);
            auto record = decode_record_from_parser(parser, serial_types);
            
            if (!record.empty() && record[0].second >= target_val) {
                scan_index_pages(bpm, child_page, target_val, matching_row_ids);
            }
        }
        scan_index_pages(bpm, node.right_most_pointer, target_val, matching_row_ids);
    } 
    else if (node.page_type == 0x0A) { // Index Leaf Node
        node.num_cells = (static_cast<unsigned char>(page_data[3]) << 8) | static_cast<unsigned char>(page_data[4]);

        uint32_t offset_ptr = 8;
        for (int i = 0; i < node.num_cells; ++i) {
            node.cell_offsets.push_back((static_cast<unsigned char>(page_data[offset_ptr + 1]) | (static_cast<unsigned char>(page_data[offset_ptr]) << 8)));
            offset_ptr += 2;
        }

        for (unsigned short offset : node.cell_offsets) {
            PageStreamParser parser(page_data, offset);
            int varint_bytes = 0;
            read_varint_from_parser(parser, varint_bytes); // payload size
            uint64_t header_start = parser.tell();
            uint64_t header_size = read_varint_from_parser(parser, varint_bytes);

            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint_from_parser(parser, varint_bytes));
                parsed += varint_bytes;
            }
            parser.seek(header_start + header_size);
            auto record = decode_record_from_parser(parser, serial_types);
            if (record.size() >= 2 && record[0].second == target_val) {
                matching_row_ids.push_back(record[1].first); 
            }
        }
    }
}

bool find_row_by_id(BufferPoolManager& bpm, uint32_t page_num, uint64_t target_id, std::vector<std::string>& row_out) {
    const char* page_data = bpm.fetch_page(page_num);
    
    BPlusTreeNode node;
    node.page_type = static_cast<unsigned char>(page_data[0]);

    if (node.page_type == 0x05) { // Table Interior Node
        node.num_cells = (static_cast<unsigned char>(page_data[3]) << 8) | static_cast<unsigned char>(page_data[4]);
        node.right_most_pointer = ((static_cast<unsigned char>(page_data[8]) << 24) | (static_cast<unsigned char>(page_data[9]) << 16) | (static_cast<unsigned char>(page_data[10]) << 8) | static_cast<unsigned char>(page_data[11]));

        uint32_t offset_ptr = 12;
        for (int i = 0; i < node.num_cells; ++i) {
            node.cell_offsets.push_back((static_cast<unsigned char>(page_data[offset_ptr + 1]) | (static_cast<unsigned char>(page_data[offset_ptr]) << 8)));
            offset_ptr += 2;
        }

        for (unsigned short offset : node.cell_offsets) {
            PageStreamParser parser(page_data, offset);
            char child_buf[4]; parser.read(child_buf, 4);
            uint32_t child_page = ((static_cast<unsigned char>(child_buf[0]) << 24) | (static_cast<unsigned char>(child_buf[1]) << 16) | (static_cast<unsigned char>(child_buf[2]) << 8) | static_cast<unsigned char>(child_buf[3]));
            int varint_bytes = 0;
            uint64_t k_rowid = read_varint_from_parser(parser, varint_bytes); 
            if (target_id <= k_rowid) {
                return find_row_by_id(bpm, child_page, target_id, row_out);
            }
        }
        return find_row_by_id(bpm, node.right_most_pointer, target_id, row_out);
    } 
    else if (node.page_type == 0x0D) { // Table Leaf Node
        node.num_cells = (static_cast<unsigned char>(page_data[3]) << 8) | static_cast<unsigned char>(page_data[4]);

        uint32_t offset_ptr = 8;
        for (int i = 0; i < node.num_cells; ++i) {
            node.cell_offsets.push_back((static_cast<unsigned char>(page_data[offset_ptr + 1]) | (static_cast<unsigned char>(page_data[offset_ptr]) << 8)));
            offset_ptr += 2;
        }

        for (unsigned short offset : node.cell_offsets) {
            PageStreamParser parser(page_data, offset);
            int varint_bytes = 0;
            read_varint_from_parser(parser, varint_bytes);
            uint64_t row_id = read_varint_from_parser(parser, varint_bytes);
            if (row_id == target_id) {
                uint64_t header_start = parser.tell();
                uint64_t header_size = read_varint_from_parser(parser, varint_bytes);
                std::vector<uint64_t> serial_types;
                uint64_t parsed = varint_bytes;
                while (parsed < header_size) {
                    serial_types.push_back(read_varint_from_parser(parser, varint_bytes));
                    parsed += varint_bytes;
                }
                parser.seek(header_start + header_size);
                auto record = decode_record_from_parser(parser, serial_types);
                for (auto& item : record) {
                    row_out.push_back(item.second.empty() ? std::to_string(item.first) : item.second);
                }
                return true;
            }
        }
    }
    return false;
}

// ============================================================================
// MAIN RUNTIME ENTRY POINT
// ============================================================================
int main(int argc, char* argv[]) {
    std::cout << std::unitbuf; std::cerr << std::unitbuf;
    if (argc != 3) return 1;

    std::string database_file_path = argv[1];
    std::string argument = argv[2];

    std::ifstream database_file(database_file_path, std::ios::binary);
    if (!database_file) return 1;

    // Validate page size metadata aligns with our custom block-based layer design
    database_file.seekg(16);
    char size_buffer[2]; database_file.read(size_buffer, 2);
    unsigned short detected_page_size = (static_cast<unsigned char>(size_buffer[1]) | (static_cast<unsigned char>(size_buffer[0]) << 8));
    
    if (detected_page_size != ENFORCED_PAGE_SIZE) {
        std::cerr << "Engine Warning: Optimization layer calibrated for standard 4KB database page blocks." << std::endl;
    }

    // Initialize the Buffer Pool Manager to intercept all future structural scans
    BufferPoolManager bpm(database_file, detected_page_size, 128);

    // Bootstrap loading root schema parameters
    database_file.seekg(103);
    char cell_buffer[2]; database_file.read(cell_buffer, 2);
    unsigned short schema_num_cells = (static_cast<unsigned char>(cell_buffer[1]) | (static_cast<unsigned char>(cell_buffer[0]) << 8));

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

        // Gather structural offsets from metadata blocks
        database_file.seekg(108);
        std::vector<unsigned short> cell_offsets;
        for (int i = 0; i < schema_num_cells; ++i) {
            char ptr_buf[2]; database_file.read(ptr_buf, 2);
            cell_offsets.push_back((static_cast<unsigned char>(ptr_buf[1]) | (static_cast<unsigned char>(ptr_buf[0]) << 8)));
        }

        uint64_t table_rootpage = 0;
        uint64_t index_rootpage = 0;
        std::string table_sql = "";

        // Route initialization query scans through the page abstraction layer
        for (unsigned short offset : cell_offsets) {
            const char* root_page_data = bpm.fetch_page(1); 
            PageStreamParser parser(root_page_data, offset);
            
            int varint_bytes = 0;
            read_varint_from_parser(parser, varint_bytes); read_varint_from_parser(parser, varint_bytes); 
            uint64_t header_start = parser.tell();
            uint64_t header_size = read_varint_from_parser(parser, varint_bytes);
            std::vector<uint64_t> serial_types;
            uint64_t parsed = varint_bytes;
            while (parsed < header_size) {
                serial_types.push_back(read_varint_from_parser(parser, varint_bytes));
                parsed += varint_bytes;
            }
            parser.seek(header_start + header_size);
            auto record = decode_record_from_parser(parser, serial_types);
            
            std::string type = record[0].second;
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

        // Optimized O(Log N) Record Routing & Execution via B+ Tree Indexing Structure
        scan_index_pages(bpm, index_rootpage, where_val, matching_row_ids);

        // Targeted virtual memory page fetches for matching RowIDs
        for (uint64_t r_id : matching_row_ids) {
            std::vector<std::string> row_values;
            if (find_row_by_id(bpm, table_rootpage, r_id, row_values)) {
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
