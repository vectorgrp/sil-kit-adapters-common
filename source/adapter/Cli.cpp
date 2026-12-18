// SPDX-FileCopyrightText: Copyright 2025 Vector Informatik GmbH
// SPDX-License-Identifier: MIT

#include "Cli.hpp"

#include <atomic>
#include <future>
#include <iostream>

#include "SignalHandler.hpp"

namespace {
std::atomic<bool> errorExitRequested{false};
} // namespace

void adapters::RequestErrorExit()
{
    errorExitRequested = true;
}

int adapters::ExitCode()
{
    return errorExitRequested ? CodeErrorOther : CodeSuccess;
}

void adapters::promptForExit()
{
    std::promise<int> signalPromise;
    auto signalValue = signalPromise.get_future();
    adapters::RegisterSignalHandler([&signalPromise](auto sigNum) { signalPromise.set_value(sigNum); });

    std::cout << "Press CTRL + C to stop the process..." << std::endl;

    signalValue.wait();

    if (errorExitRequested)
        std::cout << "\nStopping after an error." << std::endl;
    else
        std::cout << "\nSignal " << signalValue.get() << " received!" << std::endl;
    std::cout << "Exiting..." << std::endl;
}