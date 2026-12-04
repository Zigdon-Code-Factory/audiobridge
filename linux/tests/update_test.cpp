#include "app_updater.h"
#include <archive.h>
#include <archive_entry.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs=std::filesystem;
void add(archive* archive,const std::string& path,const std::string& content,bool link=false){
    archive_entry* entry=archive_entry_new();
    archive_entry_set_pathname(entry,path.c_str());
    archive_entry_set_filetype(entry,link?AE_IFLNK:AE_IFREG);
    archive_entry_set_perm(entry,0755);
    if(link){archive_entry_set_symlink(entry,"/tmp");archive_entry_set_size(entry,0);}
    else archive_entry_set_size(entry,content.size());
    assert(archive_write_header(archive,entry)==ARCHIVE_OK);
    if(!link)assert(archive_write_data(archive,content.data(),content.size())==static_cast<ssize_t>(content.size()));
    archive_entry_free(entry);
}
void create(const fs::path& path,const std::string& bad="",bool link=false){
    archive* a=archive_write_new();
    archive_write_set_format_pax_restricted(a);archive_write_add_filter_gzip(a);
    assert(archive_write_open_filename(a,path.c_str())==ARCHIVE_OK);
    add(a,"bundle/.audiobridge-portable","audiobridge-server-linux-v1\n");
    add(a,"bundle/audiobridge-server","fixture");
    for(const auto* file:{"lib/libonnxruntime.so.1","voice-models/silero_vad.onnx",
        "voice-models/deepfilternet3_streaming.onnx","voice-models/fastenhancer_l.onnx",
        "voice-models/dpdfnet8_48khz_hr.onnx","voice-models/fastenhancer_zoom_ft_v5.onnx",
        "voice-models/garble_v6_distilled_streaming.onnx","voice-models/fastenhancer_openal.onnx",
        "voice-models/tiny_openal_first_pass.onnx","voice-models/tiny_openal_refined.onnx"})
        add(a,std::string("bundle/")+file,"fixture");
    if(!bad.empty())add(a,bad,"fixture",link);
    assert(archive_write_close(a)==ARCHIVE_OK);archive_write_free(a);
}
int main(int argc,char** argv){
    if(argc==2){
        std::string tmp="/tmp/audiobridge-archive-check-XXXXXX";assert(mkdtemp(tmp.data()));
        bool ok=linux_update::extractBundle(argv[1],tmp);
        fs::remove_all(tmp);
        return ok?0:1;
    }
    const std::string asset="audiobridge-server-debian-12-x64.tar.gz";
    const std::string digest(64,'a');
    std::string metadata="{\"tag_name\":\"v0.3.0\",\"assets\":[{\"name\":\""+asset+
        "\",\"browser_download_url\":\"https://github.com/Zigdon-Code-Factory/audiobridge/releases/download/v0.3.0/"+asset+
        "\",\"digest\":\"sha256:"+digest+"\",\"size\":123}]}";
    auto release=linux_update::parseRelease(metadata,"0.2.9",asset);
    assert(release&&release->version=="0.3.0"&&release->sha256==digest&&release->size==123);
    assert(!linux_update::parseRelease(metadata,"0.3.0",asset));
    assert(linux_update::parseRelease(metadata,"0.2.9","other-platform")->url.empty());
    auto untrusted=metadata;auto host=untrusted.find("github.com");untrusted.replace(host,10,"example.net");
    bool rejected=false;try{(void)linux_update::parseRelease(untrusted,"0.2.9",asset);}catch(...){rejected=true;}assert(rejected);
    std::string root="/tmp/audiobridge-update-test-XXXXXX";assert(mkdtemp(root.data()));
    auto archive=fs::path(root)/"update.tar.gz";
    create(archive);
    const auto target=fs::path(root)/"valid";fs::create_directory(target);
    assert(linux_update::extractBundle(archive,target));
    assert(linux_update::validPortable(target/"bundle"));
    assert(linux_update::sha256(archive).size()==64);
    for(auto bad:{"bundle/../outside","/tmp/absolute","bundle/unknown.exe","bundle/audiobridge-server"}){
        create(archive,bad);const auto stage=fs::path(root)/"bad";fs::create_directory(stage);
        assert(!linux_update::extractBundle(archive,stage));fs::remove_all(stage);
    }
    create(archive,"bundle/lib/libonnxruntime.so",true);
    const auto stage=fs::path(root)/"link";fs::create_directory(stage);
    assert(!linux_update::extractBundle(archive,stage));
    // Test a real atomic directory swap and rollback against disposable
    // copies, including retention of the old bundle on success.
    const auto install=fs::path(root)/"installed";
    const auto staged=fs::path(root)/".audiobridge-stage-fixture"/"bundle";
    fs::copy(target/"bundle",install,fs::copy_options::recursive);
    fs::create_directories(staged.parent_path());
    fs::copy(target/"bundle",staged,fs::copy_options::recursive);
    std::ofstream(staged/"new-version")<<"new";
    assert(!linux_update::swapPortableBundle(install,staged,[&](const fs::path& binary){
        assert(binary==install/"audiobridge-server"&&fs::exists(install/"new-version"));
        return false;
    }));
    assert(!fs::exists(install/"new-version")&&fs::exists(staged/"new-version"));
    assert(linux_update::swapPortableBundle(install,staged,[&](const fs::path& binary){
        return binary==install/"audiobridge-server"&&fs::exists(install/"new-version");
    }));
    assert(fs::exists(install/"new-version")&&!fs::exists(staged));
    fs::remove_all(root);
}
