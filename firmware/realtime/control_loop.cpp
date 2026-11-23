#include "control_loop.h"
#include "python_link.h"
#include "wheel.h"
#include "imu.h"

#include <iostream>
#include <fstream>
#include <chrono>
#include <thread>
#include <sched.h>
#include <sched.h>
#include <cstdio>
#include <nlohmann/json.hpp>

// constants
const float batt_nominal = 11.1; //V (3s LiPo)
float v_batt_filtered = batt_nominal;

float k_p_balance = 0.12f; //tunable
float k_i_balance = 0.0f; //tunable
float k_d_balance = 0.0f; //tunable
float sp_balance = 0.0f; //tunable and graphed
float err_balance = 0.0f; //graphed
float p_balance = 0.0f; //graphed
float i_balance = 0.0f; //graphed
float d_balance = 0.0f; //graphed
float output_balance = 0.0f; //graphed

//history
float integral_balance = 0.0f;
float prev_err_balance = 0.0f;

constexpr int LOOP_HZ   = 200;
constexpr double PERIOD_MS = 1000.0 / LOOP_HZ;
constexpr auto   PERIOD    = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(PERIOD_MS));

Imu imu;

PythonLink py;

const auto program_start = std::chrono::steady_clock::now();

// configure wheels

inline WheelConfig left_wheel_config() {
    WheelConfig c;
    c.i2c_dev = "/dev/i2c-1"; // primary bus
    c.pwm_channel = 1; // GPIO13 (PWMA)
    c.in1_pin = 23; // AIN1
    c.in2_pin = 24; // AIN2
    c.wheel_radius_m = 0.0335f;
    return c;
}

inline WheelConfig right_wheel_config() {
    WheelConfig c;
    c.i2c_dev = "/dev/i2c-0"; // secondary bus
    c.pwm_channel = 0; // GPIO12 (PWMB)
    c.in1_pin = 16; // BIN1
    c.in2_pin = 20; // BIN2
    c.wheel_radius_m = 0.0335f;
    c.invert_encoder = true;
    return c;
}

Wheel l_wheel(left_wheel_config());
Wheel r_wheel(right_wheel_config());

bool enabled = false;

int main() {
    //start python communication
    py.start();

    //force scheduler to "real time" on this core/thread (single core processor)
    sched_param param{};
    param.sched_priority = 80; 
    if (sched_setscheduler(0, SCHED_FIFO, &param) != 0)
        perror("could not schedule");   // scheduling failed


    auto last = std::chrono::steady_clock::now();
    auto next = last;
    int tick = 0;

    init();

    // runs every tick (behind the scenes)
    while(true){
        //calculate dt
        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - last).count()*1000; 
        last = now;

        // check for overruns
        if (dt > 1.5 * PERIOD_MS) {
            py.send("CTRL_OR", dt - PERIOD_MS);
            next = std::chrono::steady_clock::now();   // resync
        }

        // send the frequency to the hmi through python
        if(tick%(LOOP_HZ*2) == 0){ // every 2s
            py.send("ctrl_hz", 1000.0/dt);
        }
        

        periodic(dt, tick);

        
        tick++;
        next += PERIOD;
        std::this_thread::sleep_until(next);
    }

    return 0;
}

// set up (in front of the scenes)
void init(){
    imu.init();

    load_tuning();

    bool l_ok = l_wheel.init();
    bool r_ok = r_wheel.init();
    if (!l_ok || !r_ok) { //handle errors
        py.send("info", "wheel init failed");
    }
    l_wheel.pwm_deadband = 0.03;
    r_wheel.pwm_deadband = 0.02;
    //start at 0
    l_wheel.set_duty(0.0f);
    r_wheel.set_duty(0.0f);
}

// runs every tick (in front of the scenes)
void periodic(float dt, int current_tick){
    // check for messages from python
    while (auto msg = py.get_next_msg()) {
        auto& [type, value] = *msg;
        if(type == "ESTOP"){ // safety #1 priotity
            exit(EXIT_SUCCESS);
        }else if(type == "disable"){
            enabled = false;
            l_wheel.disable(); //disables both (STBY low)
            l_wheel.set_duty(0.0f);
            r_wheel.set_duty(0.0f);
        }else if(type == "enable"){
            enabled = true;
            l_wheel.enable(); //enables both (STBY high)
            py.send("None", "Enabling!");
        }else if(type == "tuning" && value.is_object() && value.size() == 1 && value.begin().value().is_number()){
            const std::string key = value.begin().key();
            const float val = value.begin().value().get<float>();

            if (key == "left_pwm_deadband" && val > 0 && val < 0.25){
                l_wheel.pwm_deadband = val;
            }else if (key == "right_pwm_deadband" && val > 0 && val < 0.25){
                r_wheel.pwm_deadband = val;
            }else if (key == "imu_filter_alpha" && val > 0 && val < 1){
                imu.alpha = val;
            }else if (key == "k_p_balance" && val > 0 && val < 0.3){
                k_p_balance = val;
            }else if (key == "k_i_balance" && val > 0 && val < 0.1){
                k_i_balance = val;
            }else if (key == "k_d_balance" && val > 0 && val < 0.05){
                k_d_balance = val;
            }else if (key == "sp_balance" && val > -10 && val < 10){
                sp_balance = val;
            }
            
            save_tuning();
        }else if(type == "bat"){
            const float val = value.begin().value().get<float>();
            v_batt_filtered = 0.9 * v_batt_filtered + 0.1 * val;
        }
    }

    //update pitch
    imu.update(&dt);

    if(enabled){
        if(std::abs(imu.get_pitch()) < 10){
            output_balance = calculate_balance_PID(dt);

            const float batt_comp_factor = batt_nominal / v_batt_filtered;
            l_wheel.set_duty(output_balance*batt_comp_factor);
            r_wheel.set_duty(output_balance*batt_comp_factor);
        }else{
            l_wheel.set_duty(0.0f);
            r_wheel.set_duty(0.0f);
        }
    }

    // call motor periodics
    l_wheel.periodic(&dt);
    r_wheel.periodic(&dt);


    //send telemetry
    if (current_tick % 4 == 0) { // 50 Hz
        py.send("telemetry", {
            {"t", uptime_s()},
            {"tilt", imu.get_pitch()},
            {"rspeed", r_wheel.get_speed()},
            {"lspeed", l_wheel.get_speed()},
            {"err",    err_balance},
            {"p",      p_balance},
            {"i",      i_balance},
            {"d",      d_balance},
            {"sp_balance", sp_balance},
            {"output_balance_duty", output_balance}
        });
    }

}

float calculate_balance_PID(float dt){
    err_balance = sp_balance - imu.get_pitch();
    
    p_balance = err_balance * k_p_balance;

    integral_balance += err_balance * dt;
    i_balance = integral_balance * k_i_balance;

    d_balance = (err_balance - prev_err_balance) / dt * k_d_balance;
    prev_err_balance = err_balance;

    return p_balance + i_balance + d_balance;
}

double uptime_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now() - program_start).count();
}

bool save_tuning(const std::string& filepath) {
    nlohmann::json j = {
        {"left_pwm_deadband",  l_wheel.pwm_deadband},
        {"right_pwm_deadband", r_wheel.pwm_deadband},
        {"imu_filter_alpha",          imu.alpha},
        {"k_p_balance",        k_p_balance},
        {"k_i_balance",        k_i_balance},
        {"k_d_balance",        k_d_balance},
        {"sp_balance",         sp_balance}
    };

    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "Failed to open " << filepath << " for writing.\n";
        return false;
    }

    file << j.dump(4) << std::endl;
    return true;
}

bool load_tuning(const std::string& filepath) {
    std::ifstream file(filepath);
    if (!file.is_open()) {
        return false;
    }

    try {
        nlohmann::json j = nlohmann::json::parse(file);

        l_wheel.pwm_deadband = j.value("left_pwm_deadband",  l_wheel.pwm_deadband);
        r_wheel.pwm_deadband = j.value("right_pwm_deadband", r_wheel.pwm_deadband);
        imu.alpha            = j.value("imu_filter_alpha",   imu.alpha);
        k_p_balance          = j.value("k_p_balance",        k_p_balance);
        k_i_balance          = j.value("k_i_balance",        k_i_balance);
        k_d_balance          = j.value("k_d_balance",        k_d_balance);
        sp_balance           = j.value("sp_balance",         sp_balance);

        return true;
    } catch (const nlohmann::json::parse_error& e) {
        std::cerr << "JSON parse error: " << e.what() << '\n';
        return false;
    }
}