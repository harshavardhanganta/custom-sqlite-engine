#include <cstring>
#include <iostream>
#include <fstream>

int main(int argc, char* argv[]) {
    // Flush after every std::cout / std::cerr
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    if (argc != 3) {
        std::cerr << "Expected two arguments" << std::endl;
        return 1;
    }

    std::string database_file_path = argv[1];
    std::string command = argv[2];

    if (command == ".dbinfo") {
        std::ifstream database_file(database_file_path, std::ios::binary);
        if (!database_file) {
            std::cerr << "Failed to open the database file" << std::endl;
            return 1;
        }

        // 1. Get Database Page Size (Bytes 16-17)
        database_file.seekg(16);
        char size_buffer[2];
        database_file.read(size_buffer, 2);
        
        unsigned short page_size = (static_cast<unsigned char>(size_buffer[1]) | 
                                   (static_cast<unsigned char>(size_buffer[0]) << 8));
        
        // 2. Get Number of Tables / Cells (Bytes 103-104)
        // File header takes up 100 bytes, page header cell count is 3 bytes into the page header.
        database_file.seekg(103);
        char cell_buffer[2];
        database_file.read(cell_buffer, 2);

        unsigned short num_tables = (static_cast<unsigned char>(cell_buffer[1]) | 
                                    (static_cast<unsigned char>(cell_buffer[0]) << 8));

        // 3. Print final results
        std::cout << "database page size: " << page_size << std::endl;
        std::cout << "number of tables: " << num_tables << std::endl;
    }

    return 0;
}
