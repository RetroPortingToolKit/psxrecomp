#include "config_loader.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs=std::filesystem;
int main() {
    const auto root=fs::temp_directory_path()/("required-disc-config-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const auto config=root/"game.toml";
    auto load=[&](const std::string& hashes) {
        {std::ofstream f(config);f<<"[game]\nname=\"Test\"\nid=\"SLUS-TEST\"\nexe=\"stock.exe\"\nload_address=\"0x80010000\"\nentry_pc=\"0x80010000\"\ntext_size=\"0x1000\"\nstack_base=\"0x801ffff0\"\n"<<hashes<<"[recompiler]\nseeds=\"seeds.txt\"\n";}
        return PSXRecompV4::load_game_config(config);
    };
    auto check=[](bool ok){if(!ok)throw std::runtime_error("required-disc config regression");};
    check(load("").required_disc_sha256.empty());
    check(load("required_disc_sha256=[\""+std::string(64,'A')+"\"]\n").required_disc_sha256==std::vector<std::string>{std::string(64,'a')});
    check(load("required_disc_fps=[\""+std::string(64,'B')+"\"]\n").required_disc_fps==std::vector<std::string>{std::string(64,'b')});
    for(const auto* key:{"required_disc_sha256","required_disc_fps"}) {
        for(auto bad:std::vector<std::string>{"[]","[\"\"]","[\"abc\"]","[\""+std::string(64,'z')+"\"]"}) {
            bool rejected=false;try{(void)load(std::string(key)+"="+bad+"\n");}catch(const std::exception&){rejected=true;}check(rejected);
        }
    }
    const auto hash=std::string(64,'C');
    const auto files=load("[game.required_disc_files]\n\"B.DAT\"={sha256=\""+hash+"\",lba=30}\n\"A/A.DAT\"=\""+hash+"\"\n").required_disc_files;
    check(files.size()==2&&files[0].path=="A/A.DAT"&&files[0].lba==-1&&files[0].sha256==std::string(64,'c')&&
          files[1].path=="B.DAT"&&files[1].lba==30);
    check(load("").required_disc_files.empty());
    for(auto bad:std::vector<std::string>{"","\"A\"=\"abc\"\n","\"A\"={sha256=\""+hash+"\"}\n",
            "\"A\"={sha256=\""+hash+"\",lba=-2}\n","\"A\"={sha256=\""+hash+"\",lba=1,size=3}\n"}) {
        bool rejected=false;try{(void)load("[game.required_disc_files]\n"+bad);}catch(const std::exception&){rejected=true;}check(rejected);
    }
    fs::remove(config);fs::remove(root);
    std::cout<<"Required original-disc config: normalization and malformed/empty policies pass\n";
}
