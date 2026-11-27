#pragma once
#include <sstream>
#include <map>
#include <stdexcept>
#include <functional>

namespace tra::setup {
enum class Kind { Toggle, Number, Choice };
struct Option {
    int file; std::string section,key; std::wstring label,help; Kind kind;
    std::string fallback,initial; int minimum=0,maximum=0;
    std::vector<std::string> choices;
    std::string value;
};
inline std::string trim(std::string value) {
    auto begin=value.find_first_not_of(" \t\r\n"); if (begin==std::string::npos) return {};
    auto end=value.find_last_not_of(" \t\r\n");return value.substr(begin,end-begin+1);
}
inline std::wstring toWide(const std::string& value) {
    if (value.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),nullptr,0);
    std::wstring out(n,L'\0');MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),out.data(),n);return out;
}
inline std::string toUtf8(const std::wstring& value) {
    int n=WideCharToMultiByte(CP_UTF8,0,value.data(),int(value.size()),nullptr,0,nullptr,nullptr);
    std::string out(n,'\0');WideCharToMultiByte(CP_UTF8,0,value.data(),int(value.size()),out.data(),n,nullptr,nullptr);return out;
}
inline std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary);
    if (!file) { if (std::filesystem::exists(path)) throw std::runtime_error("Cannot read configuration file"); return {}; }
    return std::string(std::istreambuf_iterator<char>(file),{});
}
inline std::string sectionOf(const std::string& line) {
    auto s=trim(line);if (s.empty()||s[0]!='[') return {};
    auto end=s.find(']');return end==std::string::npos ? "" : trim(s.substr(1,end-1));
}
inline std::string patchValue(const std::string& original,const std::string& section,const std::string& key,const std::string& value) {
    const std::string newline=original.find("\r\n")!=std::string::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;std::istringstream stream(original);std::string line;
    while (std::getline(stream,line)) { if (!line.empty()&&line.back()=='\r') line.pop_back();lines.push_back(line); }
    std::string current;bool found=false;size_t insert=lines.size();bool sectionFound=section.empty();
    for (size_t i=0;i<lines.size();++i) {
        auto stripped=trim(lines[i]);
        if (!stripped.empty()&&stripped[0]=='[') {
            if (current==section && sectionFound && insert==lines.size()) insert=i;
            current=sectionOf(stripped);
            if (current==section) { sectionFound=true;insert=lines.size(); }
            continue;
        }
        if (current!=section || stripped.empty() || stripped[0]=='#') continue;
        auto equals=lines[i].find('=');if (equals==std::string::npos || trim(lines[i].substr(0,equals))!=key) continue;
        auto comment=lines[i].find('#',equals+1);
        lines[i]=lines[i].substr(0,equals+1)+" "+value+(comment==std::string::npos?"":" "+lines[i].substr(comment));found=true;break;
    }
    if (!found) {
        if (!sectionFound) {
            if (!lines.empty()&&!lines.back().empty()) lines.push_back("");
            lines.push_back("["+section+"]");insert=lines.size();
        }
        lines.insert(lines.begin()+insert,key+" = "+value);
    }
    std::string result;for (const auto& item : lines) result+=item+newline;return result;
}
struct Document {
    std::filesystem::path path; std::string original,error; bool existed=false;
    toml::table parsed;
};
struct Configuration {
    std::array<Document,3> docs;
    std::vector<Option> options;
    Configuration() {
        wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);
        auto directory=std::filesystem::path(exe).parent_path()/L"user_data";
        const wchar_t* names[]{L"tweaks.toml",L"geometry.toml",L"dxvk.conf"};
        for (int i=0;i<3;++i) {
            docs[i].path=directory/names[i];docs[i].existed=std::filesystem::exists(docs[i].path);
            try { docs[i].original=readFile(docs[i].path);if (i<2) docs[i].parsed=toml::parse(docs[i].original); }
            catch (const std::exception& e) { docs[i].error=e.what(); }
        }
        auto toggle=[&](int file,const char* section,const char* key,const wchar_t* label,bool value,const wchar_t* help=L"") {
            options.push_back({file,section,key,label,help,Kind::Toggle,value?"true":"false"});
        };
        auto number=[&](int file,const char* section,const char* key,const wchar_t* label,int value,int lo,int hi,const wchar_t* help=L"") {
            Option o{file,section,key,label,help,Kind::Number,std::to_string(value)};o.minimum=lo;o.maximum=hi;options.push_back(std::move(o));
        };
        auto choice=[&](int file,const char* section,const char* key,const wchar_t* label,const char* value,std::vector<std::string> choices,const wchar_t* help=L"") {
            Option o{file,section,key,label,help,Kind::Choice,value};o.choices=std::move(choices);options.push_back(std::move(o));
        };
        toggle(0,"screens","show_copyright",L"Copyright screen",true);
        toggle(0,"screens","show_loading",L"Loading screen",true);
        toggle(0,"display","borderless_fullscreen",L"Borderless fullscreen",true);
        toggle(0,"graphics","smaa",L"SMAA antialiasing",false);
        choice(0,"graphics","ambient_occlusion",L"Ambient occlusion","cacao",{"cacao","assao","gtao","native","off"});
        toggle(0,"raytracing","enabled",L"Ray tracing",true);
        toggle(0,"raytracing","pathtracing",L"Path-traced lighting",true);
        number(0,"raytracing","grid_resolution_percent",L"Ray grid resolution (%)",25,1,100,L"Higher values cost more GPU memory. Restart the game after changing this setting.");
        choice(0,"raytracing","backend",L"Ray intersection backend","radeon",{"radeon","native"});
        choice(0,"raytracing","debug_view",L"Renderer diagnostic view","off",{"off","lighting","ao","albedo","pathtrace"});
        toggle(0,"raytracing","denoise",L"Path-tracing denoising",true);
        toggle(0,"raytracing","fidelityfx_gi",L"FidelityFX GI",true);
        toggle(0,"testing","auto_overwrite_saves",L"Skip save confirmations",false,L"Enables unattended testing behavior. Keep disabled for normal play.");
        number(1,"geometry","subdivisions",L"Reserved subdivision level",4,1,16,L"Reserved general subdivision setting. Lara refinement is controlled separately.");
        toggle(1,"geometry","lara_mesh_8x",L"Lara mesh refinement",false);
        toggle(1,"world","enabled",L"World tessellation",false,L"World tessellation is bypassed while path tracing is enabled.");
        number(1,"world","level",L"World tessellation level",4,1,6);
        number(1,"world","relief",L"Surface relief (%)",35,0,100);
        number(2,"","d3d9.maxFrameRate",L"FPS limit (0 = unlimited)",180,0,1000);
        choice(2,"","d3d9.presentInterval",L"VSync interval (-1 = game)","0",{"-1","0","1","2","3","4"});
        toggle(2,"","d3d9.experimentalSdrToHdr",L"SDR-to-HDR conversion",false,L"Requires Windows HDR. Restart the game after changing this setting.");
        choice(2,"","d3d9.samplerAnisotropy",L"Anisotropic filtering","16",{"-1","1","2","4","8","16"});
        for (auto& o:options) {
            o.initial=o.fallback;
            if (o.file<2) {
                const auto* table=docs[o.file].parsed.get_as<toml::table>(o.section);
                const auto* node=table?table->get(o.key):nullptr;
                if (!node) continue;
                if (o.kind==Kind::Toggle) { if (auto b=node->value<bool>()) o.initial=*b?"true":"false"; }
                else if (o.kind==Kind::Number) { if (auto n=node->value<int64_t>()) o.initial=std::to_string(*n); }
                else if (auto value=node->value<std::string>()) o.initial=*value;
            } else {
                std::istringstream lines(docs[2].original);std::string line;
                while (std::getline(lines,line)) {
                    auto equals=line.find('=');if (equals==std::string::npos || trim(line.substr(0,equals))!=o.key) continue;
                    auto value=trim(line.substr(equals+1,line.find('#',equals+1)-equals-1));
                    if (o.kind==Kind::Toggle) o.initial=(value=="True"||value=="true")?"true":"false";
                    else o.initial=value;
                    break;
                }
            }
        }
        for (auto& o:options) o.value=o.initial;
    }
    std::string readControl(const Option& o) const { return o.value; }
    void setControl(Option& o,const std::string& value) { o.value=value; }
    void save() {
        std::array<std::string,3> proposed;std::array<bool,3> changed{};
        for (int i=0;i<3;++i) proposed[i]=docs[i].original;
        for (const auto& o:options) {
            auto value=readControl(o);if (value==o.initial) continue;
            if (!docs[o.file].error.empty()) throw std::runtime_error("A configuration file is invalid or unreadable. Fix it before saving Advanced settings.");
            if (o.kind==Kind::Number) {
                size_t consumed=0;long long n;
                try { n=std::stoll(value,&consumed); } catch (...) { throw std::runtime_error(toUtf8(o.label)+": enter a whole number."); }
                if (consumed!=value.size() || n<o.minimum || n>o.maximum)
                    throw std::runtime_error(toUtf8(o.label)+": enter a number from "+std::to_string(o.minimum)+" to "+std::to_string(o.maximum)+".");
                value=std::to_string(n);
            }
            std::string encoded=value;
            if (o.file<2 && o.kind==Kind::Choice) encoded='"'+value+'"';
            if (o.file==2 && o.kind==Kind::Toggle) encoded=value=="true"?"True":"False";
            proposed[o.file]=patchValue(proposed[o.file],o.section,o.key,encoded);changed[o.file]=true;
        }
        std::array<std::filesystem::path,3> temporary;std::vector<int> applied;
        const auto cleanup=[&] { for (const auto& p:temporary) if (!p.empty()) DeleteFileW(p.c_str()); };
        try {
            for (int i=0;i<3;++i) if (changed[i]) {
                if (std::filesystem::exists(docs[i].path)!=docs[i].existed || readFile(docs[i].path)!=docs[i].original)
                    throw std::runtime_error("A configuration file changed outside setup. Reopen setup to load its latest values.");
                if (i<2) { auto check=toml::parse(proposed[i]);(void)check; }
                temporary[i]=docs[i].path;temporary[i]+=L".setup-"+std::to_wstring(GetCurrentProcessId())+L".tmp";
                std::ofstream output(temporary[i],std::ios::binary|std::ios::trunc);output<<proposed[i];output.close();
                if (!output) throw std::runtime_error("Cannot prepare the configuration files for saving.");
            }
            for (int i=0;i<3;++i) if (changed[i]) {
                if (!MoveFileExW(temporary[i].c_str(),docs[i].path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Cannot save a configuration file. Check folder permissions.");
                applied.push_back(i);
            }
        } catch (...) {
            for (auto i:applied) {
                if (!docs[i].existed) DeleteFileW(docs[i].path.c_str());
                else { std::ofstream rollback(temporary[i],std::ios::binary|std::ios::trunc);rollback<<docs[i].original;rollback.close();MoveFileExW(temporary[i].c_str(),docs[i].path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH); }
            }
            cleanup();throw;
        }
        cleanup();
        for (int i=0;i<3;++i) if (changed[i]) { docs[i].original=proposed[i];docs[i].existed=true; }
        for (auto& o:options) o.initial=readControl(o);
    }
};
}
