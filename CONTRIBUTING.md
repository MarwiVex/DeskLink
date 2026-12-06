# Contributing to DeskLink

Thank you for your interest in contributing to DeskLink!

## Development Setup
1. Install **Visual Studio 2022** with the **Desktop development with C++** workload and Windows 10/11 SDK.
2. Install **CMake 3.24+** and **Git**.
3. Configure, build, and run tests:
   ```powershell
   cmake -B build -G "Visual Studio 17 2022" -A x64
   cmake --build build --config Release --parallel
   ctest --test-dir build -C Release --output-on-failure
   ```

## Guidelines
- Keep real-time input hooks (`WH_MOUSE_LL`, `WH_KEYBOARD_LL`) strictly lock-free and allocation-free.
- Maintain strict FIFO ordering on Control TCP injection and non-blocking UDP delivery for mouse deltas and audio.
- Ensure all `ctest` suites pass before opening a pull request.
