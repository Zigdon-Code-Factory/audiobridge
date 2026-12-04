#include "app_updater.h"
#include "linux_platform.h"
#include "app_version.h"
#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>
#include <json-glib/json-glib.h>
#include <glib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
extern char** environ;
#include <unistd.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <limits>

namespace fs=std::filesystem;
namespace {
constexpr const char* repo="https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/";
constexpr const char* api="https://api.github.com/repos/Zigdon-Code-Factory/audiobridge/releases/latest";
constexpr const char* marker="audiobridge-server-linux-v1";
constexpr uint64_t limit=1024ULL*1024*1024;
std::string jsonText(const std::string& text){
    g_autoptr(JsonNode) node=json_node_new(JSON_NODE_VALUE);json_node_set_string(node,text.c_str());
    g_autofree char* raw=json_to_string(node,FALSE);return raw?raw:"\"\"";
}
std::array<unsigned,3> versionParts(std::string version){
    if(!version.empty()&&version[0]=='v')version.erase(0,1);
    std::array<unsigned,3> out{};
    std::istringstream in(version);
    char sep;
    if(!(in>>out[0]>>sep)||sep!='.'||!(in>>out[1]>>sep)||sep!='.'||!(in>>out[2])||in.peek()!=EOF)
        throw std::runtime_error("Invalid release version");
    return out;
}
bool validHash(const std::string& hash){return hash.size()==64&&std::all_of(hash.begin(),hash.end(),[](unsigned char c){return g_ascii_isxdigit(c);});}
std::string readMarker(const fs::path& p){std::ifstream in(p);std::string text;std::getline(in,text);return text;}
bool ownedDir(const fs::path& p){struct stat st{};return lstat(p.c_str(),&st)==0&&S_ISDIR(st.st_mode)&&st.st_uid==getuid();}
bool regular(const fs::path& p){struct stat st{};return lstat(p.c_str(),&st)==0&&S_ISREG(st.st_mode);}
std::string memberString(JsonObject* obj,const char* key){
    if(!obj||!json_object_has_member(obj,key))return {};
    auto* n=json_object_get_member(obj,key);
    if(!JSON_NODE_HOLDS_VALUE(n)||json_node_get_value_type(n)!=G_TYPE_STRING)return {};
    return json_node_get_string(n)?json_node_get_string(n):"";
}
struct Transfer {
    std::string* text=nullptr;FILE* file=nullptr;uint64_t limit=0,received=0;std::atomic<bool>* closing=nullptr;
    std::function<void(double)> progress;
};
size_t writeTransfer(char* data,size_t size,size_t count,void* context){
    auto& t=*static_cast<Transfer*>(context);size_t bytes=size*count;
    if(*t.closing || bytes>t.limit-t.received)return 0;
    t.received+=bytes;
    if(t.text)t.text->append(data,bytes);
    else if(fwrite(data,1,bytes,t.file)!=bytes)return 0;
    if(t.progress)t.progress(double(t.received)/t.limit);
    return bytes;
}
int cancelTransfer(void* data,curl_off_t,curl_off_t,curl_off_t,curl_off_t){
    return static_cast<Transfer*>(data)->closing->load()?1:0;
}
void download(const std::string& url,Transfer& t){
    static std::once_flag once;
    std::call_once(once,[]{if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)throw std::runtime_error("Cannot initialize HTTPS");});
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> curl(curl_easy_init(),curl_easy_cleanup);
    if(!curl)throw std::runtime_error("Cannot initialize HTTPS");
    curl_easy_setopt(curl.get(),CURLOPT_URL,url.c_str());
    curl_easy_setopt(curl.get(),CURLOPT_USERAGENT,"AudioBridge-Linux/" AUDIOBRIDGE_VERSION);
    curl_easy_setopt(curl.get(),CURLOPT_PROTOCOLS_STR,"https");
    curl_easy_setopt(curl.get(),CURLOPT_REDIR_PROTOCOLS_STR,"https");
    curl_easy_setopt(curl.get(),CURLOPT_FOLLOWLOCATION,1L);
    curl_easy_setopt(curl.get(),CURLOPT_MAXREDIRS,4L);
    curl_easy_setopt(curl.get(),CURLOPT_FAILONERROR,1L);
    curl_easy_setopt(curl.get(),CURLOPT_CONNECTTIMEOUT,10L);
    // Model-bearing archives are hundreds of megabytes. Bound metadata checks
    // tightly, but allow slower connections to finish a full verified update.
    curl_easy_setopt(curl.get(),CURLOPT_TIMEOUT,t.file?1800L:30L);
    curl_easy_setopt(curl.get(),CURLOPT_LOW_SPEED_LIMIT,1024L);
    curl_easy_setopt(curl.get(),CURLOPT_LOW_SPEED_TIME,60L);
    curl_easy_setopt(curl.get(),CURLOPT_WRITEFUNCTION,writeTransfer);
    curl_easy_setopt(curl.get(),CURLOPT_WRITEDATA,&t);
    curl_easy_setopt(curl.get(),CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(curl.get(),CURLOPT_XFERINFOFUNCTION,cancelTransfer);
    curl_easy_setopt(curl.get(),CURLOPT_XFERINFODATA,&t);
    if(curl_easy_perform(curl.get())!=CURLE_OK)throw std::runtime_error("Official GitHub release download failed");
}
bool allowed(const std::string& path,bool directory){
    fs::path p(path);
    if(p.is_absolute()||path.find('\\')!=std::string::npos)return false;
    for(const auto& part:p)if(part==".."||part==".")return false;
    if(path=="bundle"||path=="bundle/")return directory;
    if(path.rfind("bundle/",0)!=0)return false;
    const auto sub=path.substr(7);
    if(directory)return sub=="lib"||sub=="lib/"||sub=="voice-models"||sub=="voice-models/"||
        sub=="licenses"||sub=="licenses/"||sub.rfind("licenses/",0)==0||sub.rfind("voice-models/licenses",0)==0;
    if(sub=="audiobridge-server"||sub==".audiobridge-portable"||sub=="README.md")return true;
    if(sub.rfind("lib/libonnxruntime",0)==0&&sub.find('/',4)==std::string::npos&&sub.find(".so")!=std::string::npos)return true;
    if(sub.rfind("voice-models/",0)==0&&fs::path(sub).extension()==".onnx"&&sub.find('/',13)==std::string::npos)return true;
    return sub.rfind("licenses/",0)==0||sub.rfind("voice-models/licenses/",0)==0;
}
fs::path tempDir(const fs::path& parent,const char* prefix){
    std::string pattern=(parent/(std::string(prefix)+"XXXXXX")).string();
    if(!mkdtemp(pattern.data()))throw std::runtime_error("Cannot create private update staging directory");
    return fs::path(pattern);
}
}
namespace linux_update {
std::string assetName(){
    std::ifstream in("/etc/os-release");std::string line,id,version;
    while(std::getline(in,line)){
        auto eq=line.find('=');if(eq==std::string::npos)continue;
        auto val=line.substr(eq+1);if(val.size()>1&&val.front()=='"'&&val.back()=='"')val=val.substr(1,val.size()-2);
        if(line.substr(0,eq)=="ID")id=val;
        if(line.substr(0,eq)=="VERSION_ID")version=val;
    }
    if(id=="arch")return "audiobridge-server-arch-x64.tar.gz";
    if((id=="ubuntu"||id=="debian")&&!version.empty())return "audiobridge-server-"+id+"-"+version+"-x64.tar.gz";
    return {};
}
std::optional<Release> parseRelease(const std::string& json,const std::string& current,const std::string& asset){
    g_autoptr(JsonParser) parser=json_parser_new();
    if(!json_parser_load_from_data(parser,json.c_str(),json.size(),nullptr))throw std::runtime_error("Invalid release metadata");
    auto* root=json_parser_get_root(parser);if(!JSON_NODE_HOLDS_OBJECT(root))throw std::runtime_error("Invalid release metadata");
    auto* obj=json_node_get_object(root);
    auto tag=memberString(obj,"tag_name");
    if(versionParts(tag)<=versionParts(current))return std::nullopt;
    const std::string version=tag[0]=='v'?tag.substr(1):tag;
    if(asset.empty())return Release{version,"","",0};
    auto* assets=json_object_get_member(obj,"assets");
    if(!assets||!JSON_NODE_HOLDS_ARRAY(assets))throw std::runtime_error("Release assets missing");
    auto* list=json_node_get_array(assets);
    for(guint i=0;i<json_array_get_length(list);++i){
        auto* n=json_array_get_element(list,i);if(!JSON_NODE_HOLDS_OBJECT(n))continue;
        auto* a=json_node_get_object(n);
        if(memberString(a,"name")!=asset)continue;
        auto url=memberString(a,"browser_download_url"),digest=memberString(a,"digest");
        auto* sizeNode=json_object_get_member(a,"size");
        const auto size=sizeNode&&JSON_NODE_HOLDS_VALUE(sizeNode)?json_node_get_int(sizeNode):0;
        const std::string expected=std::string(repo)+tag+"/"+asset;
        if(url!=expected||digest.rfind("sha256:",0)!=0||!validHash(digest.substr(7))||size<=0||uint64_t(size)>limit)
            throw std::runtime_error("Release asset verification metadata missing or invalid");
        return Release{version,url,digest.substr(7),static_cast<uint64_t>(size)};
    }
    return Release{version,"","",0};
}
std::string sha256(const fs::path& path){
    std::ifstream in(path,std::ios::binary);if(!in)return {};
    g_autoptr(GChecksum) hash=g_checksum_new(G_CHECKSUM_SHA256);
    std::array<char,65536> bytes;
    while(in){in.read(bytes.data(),bytes.size());g_checksum_update(hash,reinterpret_cast<const guchar*>(bytes.data()),in.gcount());}
    return in.eof()?g_checksum_get_string(hash):"";
}
bool validPortable(const fs::path& dir){
    return ownedDir(dir)&&regular(dir/".audiobridge-portable")&&readMarker(dir/".audiobridge-portable")==marker&&
        regular(dir/"audiobridge-server")&&access((dir/"audiobridge-server").c_str(),X_OK)==0;
}
bool extractBundle(const fs::path& source,const fs::path& destination){
    std::unique_ptr<archive,decltype(&archive_read_free)> a(archive_read_new(),archive_read_free);
    archive_read_support_filter_gzip(a.get());archive_read_support_format_tar(a.get());
    if(archive_read_open_filename(a.get(),source.c_str(),65536)!=ARCHIVE_OK)return false;
    archive_entry* entry=nullptr;uint64_t total=0;size_t entries=0;int rc;
    while((rc=archive_read_next_header(a.get(),&entry))==ARCHIVE_OK){
        if(++entries>256)return false;
        const char* raw=archive_entry_pathname(entry);
        if(!raw||archive_entry_symlink(entry)||archive_entry_hardlink(entry))return false;
        const std::string path=raw;
        const auto kind=archive_entry_filetype(entry);
        if((kind!=AE_IFREG&&kind!=AE_IFDIR)||!allowed(path,kind==AE_IFDIR))return false;
        const auto target=destination/fs::path(path);
        std::error_code ec;
        if(kind==AE_IFDIR){fs::create_directories(target,ec);if(ec)return false;continue;}
        const auto size=archive_entry_size(entry);
        if(size<0||uint64_t(size)>limit-total)return false;
        total+=size;
        fs::create_directories(target.parent_path(),ec);if(ec)return false;
        const int fd=open(target.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,path=="bundle/audiobridge-server"?0700:0600);
        if(fd<0)return false;
        const bool ok=archive_read_data_into_fd(a.get(),fd)==ARCHIVE_OK&&fsync(fd)==0;
        close(fd);if(!ok)return false;
    }
    constexpr const char* required[]={"lib/libonnxruntime.so.1","voice-models/silero_vad.onnx",
        "voice-models/deepfilternet3_streaming.onnx","voice-models/fastenhancer_l.onnx",
        "voice-models/dpdfnet8_48khz_hr.onnx","voice-models/fastenhancer_zoom_ft_v5.onnx",
        "voice-models/garble_v6_distilled_streaming.onnx","voice-models/fastenhancer_openal.onnx",
        "voice-models/tiny_openal_first_pass.onnx","voice-models/tiny_openal_refined.onnx"};
    const auto bundle=destination/"bundle";
    return rc==ARCHIVE_EOF&&validPortable(bundle)&&std::all_of(std::begin(required),std::end(required),
        [&](const char* file){return regular(bundle/file)&&fs::file_size(bundle/file)>0;});
}
bool swapPortableBundle(const fs::path& targetPath,const fs::path& stagePath,
                        const std::function<bool(const fs::path&)>& launch){
    try{
        const auto target=fs::canonical(targetPath),stage=fs::canonical(stagePath);
        if(!validPortable(target)||!validPortable(stage)||stage.filename()!="bundle"||
            stage.parent_path().parent_path()!=target.parent_path()||
            stage.parent_path().filename().string().rfind(".audiobridge-stage-",0)!=0)return false;
        auto backup=tempDir(target.parent_path(),".audiobridge-backup-");
        fs::remove(backup);
        fs::rename(target,backup);
        try{fs::rename(stage,target);}
        catch(...){fs::rename(backup,target);throw;}
        bool started=false;
        try{started=launch(target/"audiobridge-server");}catch(...){}
        if(started)return true; // successful exec never returns; test callback may
        fs::rename(target,stage);fs::rename(backup,target);
        return false;
    }catch(...){return false;}
}
int applyUpdate(const std::string& pidText,const std::string& stageText){
    try{
        size_t parsed=0;const long pid=std::stol(pidText,&parsed);
        if(parsed!=pidText.size()||pid<=1||pid>std::numeric_limits<pid_t>::max())return 1;
        bool exited=false;
        for(int i=0;i<200;++i){
            if(kill(static_cast<pid_t>(pid),0)<0&&errno==ESRCH){exited=true;break;}
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if(!exited)return 1;
        return swapPortableBundle(LinuxPlatform::exeDir(),stageText,[](const fs::path& binary){
            execl(binary.c_str(),binary.c_str(),static_cast<char*>(nullptr));
            return false;
        })?0:1;
    }catch(...){return 1;}
}
}
AppUpdater::~AppUpdater(){closing_=true;if(worker_.joinable())worker_.join();}
bool AppUpdater::busy()const{return phase_=="checking"||phase_=="downloading"||phase_=="restarting";}
void AppUpdater::state(std::string p,std::string m,double progress){
    std::lock_guard<std::mutex> lock(mutex_);phase_=std::move(p);message_=std::move(m);progress_=progress;
}
std::string AppUpdater::stateJson()const{
    std::lock_guard<std::mutex> lock(mutex_);
    return "{\"currentVersion\":\"" AUDIOBRIDGE_VERSION "\",\"phase\":"+jsonText(phase_)+",\"message\":"+jsonText(message_)+
        ",\"progress\":"+std::to_string(progress_)+(release_?",\"version\":"+jsonText(release_->version):"")+"}";
}
void AppUpdater::check(){
    {std::lock_guard<std::mutex> lock(mutex_);if(busy())return;phase_="checking";message_="Checking official GitHub release...";progress_=0;release_.reset();}
    if(worker_.joinable())worker_.join();
    worker_=std::thread([this]{
        try{
            std::string data;Transfer t{&data,nullptr,2*1024*1024,0,&closing_,{}};
            download(api,t);
            auto release=linux_update::parseRelease(data,AUDIOBRIDGE_VERSION,linux_update::assetName());
            {std::lock_guard<std::mutex> lock(mutex_);release_=release;}
            if(!release)state("current","You are on the latest version.");
            else if(release->url.empty())state("manual","Version "+release->version+" is available, but no verified bundle for this Linux distribution is published.");
            else if(!linux_update::validPortable(LinuxPlatform::exeDir()))state("manual","Version "+release->version+" is available. Update your installed package or download the matching portable bundle from the official release.");
            else state("available","Version "+release->version+" is available. Pairings and settings will be kept.");
        }catch(const std::exception& e){state("error",std::string(e.what())+". Installed files are unchanged.");}
    });
}
void AppUpdater::install(){
    linux_update::Release r;
    {std::lock_guard<std::mutex> lock(mutex_);if(phase_!="available"||!release_)return;r=*release_;phase_="downloading";message_="Downloading and verifying Linux bundle...";progress_=0;}
    if(worker_.joinable())worker_.join();
    worker_=std::thread([this,r]{
        fs::path stage;
        try{
            auto target=fs::canonical(LinuxPlatform::exeDir());
            if(!linux_update::validPortable(target))throw std::runtime_error("Only a user-owned portable bundle can self-update");
            stage=tempDir(target.parent_path(),".audiobridge-stage-");
            const auto archive=stage/"download.tar.gz";
            auto closeFile=[](FILE* f){if(f)fclose(f);};
            std::unique_ptr<FILE,decltype(closeFile)> file(fopen(archive.c_str(),"wb"),closeFile);
            if(!file)throw std::runtime_error("Cannot open update download");
            Transfer t{nullptr,file.get(),r.size,0,&closing_,[this](double p){state("downloading","Downloading and verifying Linux bundle...",p);}};
            download(r.url,t);file.reset();
            if(t.received!=r.size||linux_update::sha256(archive)!=r.sha256||!linux_update::extractBundle(archive,stage))
                throw std::runtime_error("Update verification failed");
            fs::remove(archive);
            if(closing_)throw std::runtime_error("Update cancelled");
            const auto dir=(stage/"bundle").string(),pid=std::to_string(getpid()),exe=(target/"audiobridge-server").string();
            pid_t child=0;
            char* argv[]={const_cast<char*>(exe.c_str()),const_cast<char*>("--apply-update"),
                const_cast<char*>(pid.c_str()),const_cast<char*>(dir.c_str()),nullptr};
            if(posix_spawn(&child,exe.c_str(),nullptr,nullptr,argv,environ)!=0)
                throw std::runtime_error("Cannot start update helper");
            state("restarting","Verified update ready; closing AudioBridge...");
            if(restart_)restart_();
        }catch(const std::exception& e){
            if(!stage.empty()){std::error_code ec;fs::remove_all(stage,ec);}
            state("error",std::string(e.what())+". Installed files are unchanged.");
        }
    });
}
