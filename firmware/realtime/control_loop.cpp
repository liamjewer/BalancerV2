#include "control_loop.h"
#include "python_link.h"
#include "wheel.h"
#include "imu.h"

#include <iostream>
#include <cmath>
#include <algorithm>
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

constexpr int LOOP_HZ = 200;
constexpr double PERIOD_MS = 1000.0 / LOOP_HZ;
constexpr auto PERIOD = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(PERIOD_MS));

float l_out = 0.0f;
float r_out = 0.0f;

constexpr float MAX_DRIVE_STRENGTH = 0.25f;
constexpr float MAX_TURN_STRENGTH = 0.3f;

//balance subsystem
float k_p_balance = 0.12f; //tunable
float k_i_balance = 0.0f; //tunable
float k_d_balance = 0.0f; //tunable
int filter_balance = 3; //tunable (gyro DLPF setting, 1-6)
float sp_balance = 0.0f; //tunable and graphed
float err_balance = 0.0f; //graphed
float p_balance = 0.0f; //graphed
float i_balance = 0.0f; //graphed
float d_balance = 0.0f; //graphed
float output_balance = 0.0f; //graphed

//history
float integral_balance = 0.0f;
float prev_err_balance = 0.0f;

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
    //start at 0
    l_wheel.set_duty(0.0f);
    r_wheel.set_duty(0.0f);
}

// runs every tick (in front of the scenes)
void periodic(float dt, int current_tick){
    l_out = 0.0f;
    r_out = 0.0f;

    // check for messages from python
    while (auto msg = py.get_next_msg()) {
        auto& [type, value] = *msg;
        if(type == "ESTOP"){ // safety #1 priotity
            exit(EXIT_SUCCESS);
        }else if(type == "disable"){
            enabled = false;
            l_wheel.disable(); // will stop both wheels via STBY
            r_wheel.disable();
        }else if(type == "enable"){
            enabled = true;
            l_wheel.enable(); //enables both (STBY high)
            py.send("None", "Enabling!");
        }else if(type == "tuning" && value.is_object() && value.size() == 1 && value.begin().value().is_number()){
            const std::string key = value.begin().key();
            const float val = value.begin().value().get<float>();

            if (!apply_tuning(key, val)) {
                py.send("info", key + " rejected (out of range)");
            }else{
                if (!save_tuning()){ 
                    py.send("info", "failed to save tuning");
                }else{
                    py.send("info", "Tuning Saved");
                }
            }
        }else if(type == "bat"){
            const float val = value.begin().value().get<float>();
            v_batt_filtered = 0.9 * v_batt_filtered + 0.1 * val;
        }else if(type == "drive"){
            const float val = value.begin().value().get<float>();
            l_out += val * MAX_DRIVE_STRENGTH;
            r_out += val * MAX_DRIVE_STRENGTH;
        }else if(type == "turn"){
            const float val = value.begin().value().get<float>();
            l_out -= val * MAX_TURN_STRENGTH;
            r_out += val * MAX_TURN_STRENGTH;
        }
    }

    //update pitch
    imu.update(&dt);

    static bool engaged = false;
    const float pitch = std::abs(imu.get_pitch());

    if (!enabled || pitch > 10.0f) engaged = false;
    else if (pitch < 4.0f) engaged = true;

    if (enabled) {
        if (engaged) {
            output_balance = calculate_balance_PID(dt / 1000.0f);

            float rl_out = std::clamp(output_balance, -1.0f, 1.0f);

            const float batt_comp_factor = batt_nominal / v_batt_filtered;
            l_out += rl_out*batt_comp_factor;
            r_out += rl_out*batt_comp_factor;
        } else {
            integral_balance = 0.0f;
            prev_err_balance = 0.0f;
            err_balance = p_balance = i_balance = d_balance = 0.0f;
            output_balance = 0.0f;
            l_out = 0.0f;
            r_out = 0.0f;
        }
    }

    //set motor duties
    l_wheel.set_duty(l_out);
    r_wheel.set_duty(r_out);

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
            {"output_balance_duty", output_balance},
            {"rate_limited", (l_wheel.is_rate_limited() || r_wheel.is_rate_limited()) ? 1 : 0}
        });
    }
}

float calculate_balance_PID(float dt){
    err_balance = sp_balance - imu.get_pitch();
    
    p_balance = err_balance * k_p_balance;

    integral_balance += err_balance * dt;
    i_balance = integral_balance * k_i_balance;

    d_balance = imu.get_pitch_rate() * k_d_balance; // use raw gyro pitch rate reading rather than derriving the filtered pitch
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
        {"filter_balance", filter_balance},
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
    if (!file.is_open()) return false;

    try {
        nlohmann::json j = nlohmann::json::parse(file);
        if (!j.is_object()) return false;

        for (auto& [key, val] : j.items()) {
            if (!val.is_number()) continue;
            if (!apply_tuning(key, val.get<float>())) {
                std::cerr << "load_tuning: rejected " << key << "\n";
            }
        }
        return true;
    } catch (const nlohmann::json::exception& e) {
        std::cerr << "load_tuning error: " << e.what() << '\n';
        return false;
    }
}

bool apply_tuning(const std::string& key, float v) {
    if (!std::isfinite(v)) return false;

    if (key == "left_pwm_deadband" && v >= 0.0f && v <= 0.25f) {
        l_wheel.pwm_deadband = v;
    } else if (key == "right_pwm_deadband" && v >= 0.0f && v <= 0.25f) {
        r_wheel.pwm_deadband = v;
    } else if (key == "imu_filter_alpha" && v >= 0.0f && v <= 1.0f) {
        imu.alpha = v;
    } else if (key == "k_p_balance" && v >= 0.0f && v <= 0.3f) {
        k_p_balance = v;
    } else if (key == "k_i_balance" && v >= 0.0f && v <= 0.1f) {
        k_i_balance = v;
    } else if (key == "k_d_balance" && v >= 0.0f && v <= 0.05f) {
        k_d_balance = v;
    } else if (key == "sp_balance" && v >= -10.0f && v <= 10.0f) {
        sp_balance = v;
    } else if (key == "filter_balance" && v >= 1.0f && v <= 6.0f && v == std::floor(v)) {
        filter_balance = static_cast<int>(v);
        imu.set_dlpf(filter_balance);
    } else {
        return false;
    }
    return true;
}