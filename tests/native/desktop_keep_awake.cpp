// Driven by tests/linux/test_keep_awake.py: holds the computer awake until a
// line arrives, releases it, then waits for the end of the input.
#include "desktop_keep_awake.h"

#include <iostream>
#include <string>

int main()
{
    std::string line;
    desktop_keep_awake::start();
    desktop_keep_awake::start();
    std::getline(std::cin, line);
    desktop_keep_awake::stop();
    desktop_keep_awake::stop();
    std::cout << "released" << std::endl;
    std::getline(std::cin, line);
    return 0;
}
