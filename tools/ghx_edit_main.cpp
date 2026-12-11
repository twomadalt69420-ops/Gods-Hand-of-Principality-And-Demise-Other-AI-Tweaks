#include "ghx_editor.hpp"
#include <charconv>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
using namespace gh;
namespace {
uint64_t number(const std::string& s) {
    uint64_t n=0;auto r=std::from_chars(s.data(),s.data()+s.size(),n);
    if(r.ec!=std::errc{}||r.ptr!=s.data()+s.size())throw std::runtime_error("invalid integer");
    return n;
}
std::vector<std::string> tokens(const std::string& value){
    std::vector<std::string> result;size_t start=0;
    for(;;){auto end=value.find(',',start);auto item=value.substr(start,end==std::string::npos?end:end-start);
        if(item.empty())throw std::runtime_error("empty target");result.push_back(item);
        if(end==std::string::npos)break;start=end+1;}
    return result;
}
std::vector<size_t> sizes(const std::string& value){
    std::vector<size_t> result;
    for(const auto& item:tokens(value)){auto n=number(item);if(n>SIZE_MAX)throw std::runtime_error("target exceeds native size");result.push_back(size_t(n));}
    return result;
}
ghx::CompressionProfile profile(const std::string& value){
    if(value=="fast")return ghx::CompressionProfile::fast;
    if(value=="balanced")return ghx::CompressionProfile::balanced;
    if(value=="max")return ghx::CompressionProfile::maximum;
    if(value=="absolute")return ghx::CompressionProfile::absolute;
    throw std::runtime_error("unknown compression profile");
}
const char* profileName(ghx::CompressionProfile p){
    switch(p){case ghx::CompressionProfile::fast:return "fast";case ghx::CompressionProfile::balanced:return "balanced";
        case ghx::CompressionProfile::maximum:return "max";case ghx::CompressionProfile::absolute:return "absolute";default:return "legacy";}
}
GhxEditAddress address(std::istringstream& in){
    std::string b,r;if(!(in>>b>>r))throw std::runtime_error("expected block row");
    if(b=="new")return {SIZE_MAX,number(r)};
    auto block=number(b);if(block>=SIZE_MAX)throw std::runtime_error("block too large or reserved");
    return {size_t(block),number(r)};
}
std::string tail(std::istringstream& in){std::string s;std::getline(in>>std::ws,s);return s;}
}
int main(int argc,char** argv){
    try{
        GhxEditOptions admission;
        int first=1;
        while(first<argc&&std::string_view(argv[first]).starts_with("--")){
            std::string option=argv[first++];
            if(first>=argc)throw std::runtime_error("missing admission option value");
            auto n=number(argv[first++]);if(!n)throw std::runtime_error("zero admission budget");
            if(option=="--max-notes")admission.reader.maxNotes=n;
            else if((option=="--index-mib"||option=="--cache-mib")&&n<=SIZE_MAX/(1u<<20)){
                auto bytes=size_t(n)*(1u<<20);
                if(option=="--index-mib")admission.reader.indexBytes=bytes;else admission.reader.cacheBytes=bytes;
            }else throw std::runtime_error("invalid admission option");
        }
        argv+=first-1;argc-=first-1;
        if(argc<3){
            std::cerr<<"usage: ghx-edit [--max-notes N] [--index-mib N] [--cache-mib N] SOURCE list BEGIN END\n"
                     <<"       ghx-edit SOURCE.json optimize-json DESTINATION [--block-sizes LIST] [--page-targets LIST] [--section-targets LIST] [--group-targets LIST] [--profiles LIST] [--compare-adaptive] [--compare-headers] [--compare-manifests] [--train-models] [--no-reuse] [--no-source-cache] [--no-block-cache] [--workers N] [--checkpoint-workspace DIR] [--stop-after-candidates N] [--checkpoint-windows] [--stop-after-windows N] [--stop-after-histogram-blocks N] [--prune-completed-journals] [--share-candidate-objects] [--restore-object-cache-bytes N] [--restore-object-cache-policy prefix|lru] [--restore-previous-prefix] [--prune-orphan-objects]\n"
                     <<"       ghx-edit SOURCE reframe-groups DESTINATION [--directory-groups auto|0|16|64|256] [--force]\n"
                     <<"       ghx-edit SOURCE events\n"
                     <<"       ghx-edit SOURCE export-json DESTINATION.json\n"
                     <<"       ghx-edit SOURCE.json import-json DESTINATION.ghx [--section-rows N] [--directory-groups 16|64|256] [--train-models|--force-models] [--no-block-cache] [--checkpoint PATH] [--stage PATH] [--stop-after-blocks N] [--stop-after-histogram-blocks N] [--adaptive-blocks]\n"
                     <<"       ghx-edit SOURCE.json prefix-import DESTINATION.ghx --stage STAGE --stage-index INDEX --workspace DIR [--stop-after-chunks N] [--persist-pages] [--persist-final] [--stop-before-validation] [--workers 1..4] [--profile fast|balanced|max|absolute] [--adaptive-blocks] [--block-size N] [--page-rows N] [--section-rows N] [--directory-groups N]\n"
                     <<"       ghx-edit SOURCE.json stage-json DESTINATION.gxst\n"
                     <<"       ghx-edit SOURCE.json stage-index STAGE INDEX [--target-bytes N]\n"
                     <<"       ghx-edit SOURCE.json verify-stage-index STAGE INDEX\n"
                     <<"       ghx-edit SOURCE.json stage-records STAGE INDEX BEGIN END DESTINATION [--trusted-index]\n"
                     <<"       ghx-edit SOURCE apply OPERATIONS.txt DESTINATION [--profile fast|balanced|max|absolute] [--workers 1..4] [--block-size BYTES] [--reuse-blocks] [--section-rows N] [--page-rows N] [--compact-blocks] [--directory-groups 0|16|64|256] [--train-models|--force-models]\n";return 2;
        }
        std::string command=argv[2];
        if(command=="stage-index"||command=="verify-stage-index"||command=="stage-records"){
            ghx::StageIndexResult r;
            if(command=="stage-index"&&(argc==5||(argc==7&&std::string_view(argv[5])=="--target-bytes")))
                r=ghx::build_stage_index(argv[1],argv[3],argv[4],argc==7?number(argv[6]):1048576,admission.reader.maxNotes);
            else if(command=="verify-stage-index"&&argc==5)
                r=ghx::verify_stage_index(argv[1],argv[3],argv[4],admission.reader.maxNotes);
            else if(command=="stage-records"&&(argc==8||(argc==9&&std::string_view(argv[8])=="--trusted-index")))
                r=ghx::extract_stage_records(argv[1],argv[3],argv[4],argv[7],number(argv[5]),number(argv[6]),admission.reader.maxNotes,argc==9);
            else throw std::runtime_error("invalid stage index command");
            std::cout<<"{\"actual_notes\":"<<r.notes<<",\"sections\":"<<r.sections<<",\"chunks\":"<<r.chunks
                     <<",\"chunks_read\":"<<r.chunks_read<<",\"event_bytes_read\":"<<r.event_bytes_read
                     <<",\"bytes\":"<<r.bytes<<",\"valid\":true}\n";return 0;
        }
        if(command=="stage-json"&&argc==4){
            auto r=ghx::build_stage(argv[1],argv[3],admission.reader.maxNotes);
            std::cout<<"{\"actual_notes\":"<<r.notes<<",\"sections\":"<<r.sections<<",\"bytes\":"<<r.bytes<<",\"valid\":true}\n";return 0;
        }
        if(command=="prefix-import"&&argc>=4){
            ghx::WriterOptions o;o.indexed=true;o.max_notes=admission.reader.maxNotes;o.page_rows=32;o.compact_blocks=true;
            std::filesystem::path stage,index,workspace;uint64_t pause=0;bool persistPages=false,persistFinal=false,stopBeforeValidation=false;
            for(int i=4;i<argc;++i){
                std::string flag=argv[i];
                if(flag=="--adaptive-blocks"){o.adaptive_blocks=true;continue;}
                if(flag=="--persist-pages"){persistPages=true;continue;}
                if(flag=="--persist-final"){persistFinal=true;continue;}
                if(flag=="--stop-before-validation"){stopBeforeValidation=true;continue;}
                if(++i>=argc)throw std::runtime_error("missing prefix option value");
                std::string v=argv[i];
                if(flag=="--stage")stage=v;else if(flag=="--stage-index")index=v;else if(flag=="--workspace")workspace=v;
                else if(flag=="--profile")o.profile=profile(v);
                else if(flag=="--workers"){auto n=number(v);if(n<1||n>4)throw std::runtime_error("workers must be 1..4");o.workers=unsigned(n);}
                else if(flag=="--stop-after-chunks"){pause=number(v);if(!pause)throw std::runtime_error("invalid prefix pause");}
                else if(flag=="--block-size"||flag=="--page-rows"||flag=="--section-rows"||flag=="--directory-groups"){
                    auto n=number(v);if(n>SIZE_MAX)throw std::runtime_error("prefix option overflow");
                    if(flag=="--block-size")o.block_size=size_t(n);else if(flag=="--page-rows")o.page_rows=size_t(n);
                    else if(flag=="--section-rows")o.section_rows=size_t(n);else o.directory_groups=size_t(n);
                }else throw std::runtime_error("unknown prefix option");
            }
            if(stage.empty()||index.empty()||workspace.empty())throw std::runtime_error("prefix requires stage, index and workspace");
            auto r=ghx::prefix_pack_json(argv[1],stage,index,argv[3],workspace,o,pause,admission.reader.indexBytes,admission.reader.cacheBytes,persistPages,persistFinal,stopBeforeValidation);
            std::cout<<"{\"actual_notes\":"<<r.notes<<",\"reused_chunks\":"<<r.reused_chunks<<",\"new_chunks\":"<<r.new_chunks
                     <<",\"blocks\":"<<r.blocks<<",\"encoded_windows\":"<<r.encoded_windows<<",\"worker_threads_started\":"<<r.worker_threads_started
                     <<",\"reused_page_candidates\":"<<r.reused_page_candidates<<",\"new_page_candidates\":"<<r.new_page_candidates
                     <<",\"final_candidate_reused\":"<<(r.final_candidate_reused?"true":"false")
                     <<",\"final_candidate_saved\":"<<(r.final_candidate_saved?"true":"false")
                     <<",\"paused\":"<<(r.paused?"true":"false")<<",\"valid\":"<<(r.paused?"false":"true")<<"}\n";return 0;
        }
        if(command=="import-json"&&argc>=4){
            ghx::WriterOptions o;o.indexed=true;o.max_notes=admission.reader.maxNotes;o.workers=2;
            bool train=false,force=false,explicitWorkers=false;
            std::filesystem::path checkpoint,stage;uint64_t stopAfter=0,stopHistogram=0;
            for(int i=4;i<argc;++i){
                std::string option=argv[i];if(option=="--adaptive-blocks"){o.adaptive_blocks=true;continue;}if(option=="--no-block-cache"){o.reuse_identical_blocks=false;continue;}if(option=="--compact-blocks"){o.compact_blocks=true;continue;}if(option=="--train-models"||option=="--force-models"){train=true;force=force||option=="--force-models";o.compact_blocks=true;continue;}if(++i>=argc)throw std::runtime_error("missing import option value");
                std::string value=argv[i];
                if(option=="--profile"){
                    if(value=="fast")o.profile=ghx::CompressionProfile::fast;
                    else if(value=="balanced")o.profile=ghx::CompressionProfile::balanced;
                    else if(value=="max")o.profile=ghx::CompressionProfile::maximum;
                    else if(value=="absolute")o.profile=ghx::CompressionProfile::absolute;
                    else throw std::runtime_error("unknown compression profile");
                }else if(option=="--checkpoint"){
                    if(!checkpoint.empty()||value.empty())throw std::runtime_error("invalid or duplicate checkpoint");checkpoint=value;
                }else if(option=="--stage"){
                    if(!stage.empty()||value.empty())throw std::runtime_error("invalid or duplicate stage");stage=value;
                }else if(option=="--stop-after-blocks"){
                    if(stopAfter)throw std::runtime_error("duplicate pause threshold");stopAfter=number(value);if(!stopAfter)throw std::runtime_error("invalid pause threshold");
                }else if(option=="--stop-after-histogram-blocks"){
                    if(stopHistogram)throw std::runtime_error("duplicate histogram pause");stopHistogram=number(value);if(!stopHistogram)throw std::runtime_error("invalid histogram pause");
                }else if(option=="--workers"){
                    auto n=number(value);if(!n||n>4)throw std::runtime_error("workers must be 1..4");o.workers=unsigned(n);explicitWorkers=true;
                }else if(option=="--page-rows"){
                    auto n=number(value);if(n>4096)throw std::runtime_error("invalid page rows");o.page_rows=size_t(n);
                }else if(option=="--section-rows"){
                    auto n=number(value);if(!n||n>4096)throw std::runtime_error("invalid section rows");o.section_rows=size_t(n);o.compact_blocks=true;
                }else if(option=="--directory-groups"){
                    auto n=number(value);if(n!=0&&n!=16&&n!=64&&n!=256)throw std::runtime_error("invalid directory groups");o.directory_groups=size_t(n);if(n)o.compact_blocks=true;
                }else if(option=="--block-size"){
                    auto n=number(value);if(!n||n>ghx::max_block)throw std::runtime_error("invalid block size");o.block_size=size_t(n);
                }else throw std::runtime_error("unknown import option");
            }
            if((train||o.section_rows||o.directory_groups)&&!o.page_rows)o.page_rows=32;
            if(stopHistogram&&!train)throw std::runtime_error("histogram pause requires training");
            if((stopAfter||stopHistogram||!stage.empty())&&checkpoint.empty())throw std::runtime_error("pause and stage require checkpoint");
            if(!checkpoint.empty()){
                if(!explicitWorkers)o.workers=1;
                auto r=ghx::resume_pack_json(argv[1],argv[3],checkpoint,o,stopAfter,admission.reader.indexBytes,admission.reader.cacheBytes,train,force,stage,false,stopHistogram);
                std::cout<<"{\"actual_notes\":"<<r.notes<<",\"reused_blocks\":"<<r.reused_blocks<<",\"new_blocks\":"<<r.new_blocks
                         <<",\"trained_reused_blocks\":"<<r.trained_reused_blocks<<",\"trained_new_blocks\":"<<r.trained_new_blocks
                         <<",\"training_started\":"<<(r.training_started?"true":"false")
                         <<",\"histogram_reused\":"<<(r.histogram_reused?"true":"false")
                         <<",\"histogram_blocks_scanned\":"<<r.histogram_blocks_scanned
                         <<",\"histogram_blocks_reused\":"<<r.histogram_blocks_reused
                         <<",\"histogram_paused\":"<<(r.histogram_paused?"true":"false")
                         <<",\"histogram_repaired_tail\":"<<(r.histogram_repaired_tail?"true":"false")
                         <<",\"repaired_tail\":"<<(r.repaired_tail?"true":"false")<<",\"paused\":"<<(r.paused?"true":"false")
                         <<",\"valid\":"<<(r.paused?"false":"true")<<"}\n";return 0;
            }
            std::cout<<ghx::pack_json(argv[1],argv[3],o,admission.reader.indexBytes,admission.reader.cacheBytes,train,force)<<" records imported\n";return 0;
        }
        if(command=="optimize-json"&&argc>=4){
            ghx::WriterOptions o;o.indexed=true;o.compact_blocks=true;o.page_rows=32;o.profile=ghx::CompressionProfile::absolute;
            o.max_notes=admission.reader.maxNotes;o.workers=2;o.compressed_manifest=true;
            ghx::OptimizationSearch s;s.verify_index_bytes=admission.reader.indexBytes;s.verify_cache_bytes=admission.reader.cacheBytes;
            for(int i=4;i<argc;++i){
                std::string opt=argv[i];
                if(opt=="--no-source-cache"){s.cache_source_metadata=false;continue;}
                if(opt=="--checkpoint-windows"){s.checkpoint_windows=true;continue;}
                if(opt=="--prune-completed-journals"){s.prune_completed_journals=true;continue;}
                if(opt=="--share-candidate-objects"){s.share_candidate_objects=true;continue;}
                if(opt=="--restore-previous-prefix"){s.restore_previous_prefix=true;continue;}
                if(opt=="--prune-orphan-objects"){s.prune_orphan_objects=true;continue;}
                if(opt=="--no-block-cache"){o.reuse_identical_blocks=false;continue;}
                if(opt=="--no-reuse"){s.reuse_compressed_blocks=false;continue;}
                if(opt=="--compare-adaptive"){s.compare_segments=true;continue;}
                if(opt=="--compare-headers"){s.compare_headers=true;continue;}
                if(opt=="--compare-manifests"){s.compare_manifests=true;continue;}
                if(opt=="--train-models"){s.train=true;continue;}
                if(++i>=argc)throw std::runtime_error("missing optimization value");
                std::string value=argv[i];
                if(opt=="--block-sizes")s.block_sizes=sizes(value);
                else if(opt=="--page-targets")s.page_targets=sizes(value);
                else if(opt=="--section-targets")s.section_targets=sizes(value);
                else if(opt=="--group-targets")s.group_targets=sizes(value);
                else if(opt=="--profiles"){for(const auto& item:tokens(value))s.profiles.push_back(profile(item));}
                else if(opt=="--checkpoint-workspace"){if(value.empty()||!s.checkpoint_workspace.empty())throw std::runtime_error("invalid checkpoint workspace");s.checkpoint_workspace=value;}
                else if(opt=="--stop-after-candidates"){if(s.stop_after_candidates)throw std::runtime_error("duplicate candidate pause");s.stop_after_candidates=number(value);if(!s.stop_after_candidates)throw std::runtime_error("invalid candidate pause");}
                else if(opt=="--stop-after-windows"){if(s.stop_after_windows)throw std::runtime_error("duplicate window pause");s.stop_after_windows=number(value);if(!s.stop_after_windows)throw std::runtime_error("invalid window pause");}
                else if(opt=="--stop-after-histogram-blocks"){if(s.stop_after_histogram_blocks)throw std::runtime_error("duplicate histogram pause");s.stop_after_histogram_blocks=number(value);if(!s.stop_after_histogram_blocks)throw std::runtime_error("invalid histogram pause");}
                else if(opt=="--restore-object-cache-bytes")s.restore_object_cache_bytes=number(value);
                else if(opt=="--restore-object-cache-policy"){if(value=="prefix")s.restore_cache_protect_prefix=true;else if(value=="lru")s.restore_cache_protect_prefix=false;else throw std::runtime_error("invalid restore cache policy");}
                else if(opt=="--workers"){auto n=number(value);if(!n||n>4)throw std::runtime_error("workers must be 1..4");o.workers=unsigned(n);}
                else throw std::runtime_error("unknown optimization option");
            }
            auto r=ghx::optimize_json(argv[1],argv[3],o,s);
            std::cout<<"{\"notes\":"<<r.notes<<",\"bytes\":"<<r.bytes<<",\"candidates\":"<<r.candidates
                     <<",\"compression_passes\":"<<r.compression_passes<<",\"reused_layouts\":"<<r.reused_layouts
                     <<",\"training_passes\":"<<r.training_passes<<",\"reused_trained_layouts\":"<<r.reused_trained_layouts
                     <<",\"source_parse_passes\":"<<r.source_parse_passes<<",\"source_hash_passes\":"<<r.source_hash_passes
                     <<",\"checkpoint_saved\":"<<r.checkpoint_saved<<",\"checkpoint_reused\":"<<r.checkpoint_reused
                     <<",\"checkpoint_windows_saved\":"<<r.checkpoint_windows_saved<<",\"checkpoint_windows_reused\":"<<r.checkpoint_windows_reused
                     <<",\"checkpoint_histograms_reused\":"<<r.checkpoint_histograms_reused
                     <<",\"checkpoint_histogram_blocks_reused\":"<<r.checkpoint_histogram_blocks_reused<<",\"checkpoint_histogram_blocks_scanned\":"<<r.checkpoint_histogram_blocks_scanned
                     <<",\"checkpoint_journals_pruned\":"<<r.checkpoint_journals_pruned<<",\"checkpoint_journal_bytes_removed\":"<<r.checkpoint_journal_bytes_removed
                     <<",\"checkpoint_objects_saved\":"<<r.checkpoint_objects_saved<<",\"checkpoint_objects_reused\":"<<r.checkpoint_objects_reused
                     <<",\"checkpoint_object_bytes_saved\":"<<r.checkpoint_object_bytes_saved<<",\"checkpoint_object_bytes_reused\":"<<r.checkpoint_object_bytes_reused
                     <<",\"checkpoint_object_candidates_restored\":"<<r.checkpoint_object_candidates_restored
                     <<",\"checkpoint_object_verify_only_passes\":"<<r.checkpoint_object_verify_only_passes
                     <<",\"checkpoint_object_verify_only_bytes\":"<<r.checkpoint_object_verify_only_bytes
                     <<",\"checkpoint_object_inline_hash_passes\":"<<r.checkpoint_object_inline_hash_passes
                     <<",\"checkpoint_object_inline_hash_bytes\":"<<r.checkpoint_object_inline_hash_bytes
                     <<",\"checkpoint_restore_cache_hits\":"<<r.checkpoint_restore_cache_hits
                     <<",\"checkpoint_restore_cache_hit_bytes\":"<<r.checkpoint_restore_cache_hit_bytes
                     <<",\"checkpoint_restore_cache_peak_bytes\":"<<r.checkpoint_restore_cache_peak_bytes
                     <<",\"checkpoint_restore_cache_bypasses\":"<<r.checkpoint_restore_cache_bypasses
                     <<",\"checkpoint_restore_cache_bypass_bytes\":"<<r.checkpoint_restore_cache_bypass_bytes
                     <<",\"checkpoint_restore_prefix_hits\":"<<r.checkpoint_restore_prefix_hits
                     <<",\"checkpoint_restore_prefix_bytes\":"<<r.checkpoint_restore_prefix_bytes
                     <<",\"checkpoint_objects_pruned\":"<<r.checkpoint_objects_pruned<<",\"checkpoint_object_bytes_removed\":"<<r.checkpoint_object_bytes_removed
                     <<",\"paused_inside_histogram\":"<<(r.paused_inside_histogram?"true":"false")
                     <<",\"paused_inside_candidate\":"<<(r.paused_inside_candidate?"true":"false")
                     <<",\"paused\":"<<(r.paused?"true":"false")<<",\"valid\":"<<(r.paused?"false":"true")
                     <<",\"block_size\":"<<r.block_size<<",\"page_rows\":"<<r.page_rows<<",\"section_rows\":"<<r.section_rows
                     <<",\"directory_groups\":"<<r.directory_groups<<",\"revision\":"<<r.revision<<",\"base_revision\":"<<r.base_revision
                     <<",\"profile\":\""<<profileName(r.profile)<<"\",\"adaptive\":"<<(r.adaptive?"true":"false")
                     <<",\"compressed_manifest\":"<<(r.compressed_manifest?"true":"false")<<"}\n";return 0;
        }
        if(command=="reframe-groups"&&argc>=4){
            std::vector<std::size_t> widths{0,16,64,256};bool force=false;
            for(int i=4;i<argc;++i){
                std::string opt=argv[i];
                if(opt=="--force"){force=true;continue;}
                if(opt!="--directory-groups"||++i>=argc)throw std::runtime_error("invalid reframe option");
                std::string value=argv[i];
                if(value=="auto")widths={0,16,64,256};
                else{auto n=number(value);if(n!=0&&n!=16&&n!=64&&n!=256)throw std::runtime_error("invalid group width");widths={size_t(n)};force=true;}
            }
            auto r=ghx::reframe_groups(argv[1],argv[3],widths,admission.reader.maxNotes,force);
            std::cout<<"{\"notes\":"<<r.notes<<",\"source_bytes\":"<<r.source_bytes<<",\"bytes\":"<<r.bytes<<",\"width\":"<<r.width<<",\"candidates\":[";
            for(size_t i=0;i<r.candidates.size();++i){if(i)std::cout<<",";std::cout<<"{\"width\":"<<r.candidates[i].first<<",\"bytes\":"<<r.candidates[i].second<<"}";}
            std::cout<<"]}\n";return 0;
        }
        GhxEditor editor(argv[1],admission);
        if(command=="export-json"&&argc==4){std::cout<<editor.exportJson(argv[3]).written<<" records exported\n";return 0;}
        if(command=="list"&&argc==5){
            editor.reset(argv[3],argv[4]);
            for(;;){auto page=editor.next();for(auto& r:page.records)
                std::cout<<r.block<<'\t'<<r.row<<'\t'<<r.section<<'\t'<<r.json<<'\n';
                if(page.done)break;
            }
        }else if(command=="events"&&argc==3){
            size_t i=0;for(const auto& event:editor.events())std::cout<<i++<<'\t'<<event<<'\n';
        }else if(command=="apply"&&argc>=5){
            std::ifstream ops(argv[3]);if(!ops)throw std::runtime_error("cannot open operations");
            std::string line;size_t lineNo=0;
            while(std::getline(ops,line)){
                ++lineNo;if(line.size()>(1u<<20)+128)throw std::runtime_error("operation too long");
                std::istringstream in(line);std::string op;if(!(in>>op)||op[0]=='#')continue;
                try{
                    if(op=="replace"){auto a=address(in);editor.replace(a,tail(in));}
                    else if(op=="delete"){auto a=address(in);if(!tail(in).empty())throw std::runtime_error("extra arguments");editor.erase(a);}
                    else if(op=="revert"){auto a=address(in);if(!tail(in).empty())throw std::runtime_error("extra arguments");editor.revert(a);}
                    else if(op=="append"){std::string s;if(!(in>>s))throw std::runtime_error("expected section");
                        auto sec=number(s);if(sec>UINT32_MAX)throw std::runtime_error("section too large");editor.append(uint32_t(sec),tail(in));}
                    else if(op=="set-song"){std::string key;if(!(in>>key))throw std::runtime_error("expected song key");editor.setSongField(key,tail(in));}
                    else if(op=="event-append")editor.appendEvent(tail(in));
                    else if(op=="event-replace"||op=="event-delete"){
                        std::string id;if(!(in>>id))throw std::runtime_error("expected event index");
                        auto n=number(id);if(n>SIZE_MAX)throw std::runtime_error("event index too large");
                        if(op=="event-replace")editor.replaceEvent(size_t(n),tail(in));
                        else{if(!tail(in).empty())throw std::runtime_error("extra arguments");editor.eraseEvent(size_t(n));}
                    }
                    else throw std::runtime_error("unknown edit");
                }catch(const std::exception& e){throw std::runtime_error("line "+std::to_string(lineNo)+": "+e.what());}
            }
            if(!ops.eof())throw std::runtime_error("operation read failed");
            ghx::WriterOptions options;options.max_notes=admission.reader.maxNotes;options.workers=2;
            bool reuse=false,train=false,force=false;
            options.directory_groups=editor.sourceDirectoryGroups();
            for(int i=5;i<argc;++i){
                std::string option=argv[i];if(option=="--no-block-cache"){options.reuse_identical_blocks=false;continue;}if(option=="--reuse-blocks"){reuse=true;continue;}if(option=="--train-models"||option=="--force-models"){train=true;force=force||option=="--force-models";continue;}if(option=="--compact-blocks"){options.compact_blocks=true;continue;}if(++i>=argc)throw std::runtime_error("missing option value");
                std::string value=argv[i];
                if(option=="--profile"){
                    if(value=="fast")options.profile=ghx::CompressionProfile::fast;
                    else if(value=="balanced")options.profile=ghx::CompressionProfile::balanced;
                    else if(value=="max")options.profile=ghx::CompressionProfile::maximum;
                    else if(value=="absolute")options.profile=ghx::CompressionProfile::absolute;
                    else throw std::runtime_error("unknown compression profile");
                }else if(option=="--workers"){
                    auto n=number(value);if(!n||n>4)throw std::runtime_error("workers must be 1..4");
                    options.workers=unsigned(n);
                }else if(option=="--page-rows"){
                    auto n=number(value);if(n>4096)throw std::runtime_error("invalid page rows");options.page_rows=size_t(n);
                }else if(option=="--section-rows"){
                    auto n=number(value);if(!n||n>4096)throw std::runtime_error("invalid section rows");
                    options.section_rows=size_t(n);
                }else if(option=="--directory-groups"){
                    auto n=number(value);if(n!=0&&n!=16&&n!=64&&n!=256)throw std::runtime_error("invalid directory groups");options.directory_groups=size_t(n);
                }else if(option=="--block-size"){
                    auto n=number(value);if(!n||n>ghx::max_block)throw std::runtime_error("invalid block size");
                    options.block_size=size_t(n);
                }else throw std::runtime_error("unknown option: "+option);
            }
            const bool json=std::filesystem::path(argv[4]).extension()==".json";
            if(json&&(train||options.section_rows))throw std::runtime_error("model training and section paging require GHX output");
            auto r=json?editor.exportJson(argv[4]):editor.save(argv[4],options,reuse,train,force);
            std::cout<<"{\"original\":"<<r.original<<",\"removed\":"<<r.removed<<",\"added\":"<<r.added
                     <<",\"replaced\":"<<r.replaced<<",\"written\":"<<r.written
                     <<",\"revision\":"<<r.revision<<",\"reused_blocks\":"<<r.reusedBlocks<<",\"reused_records\":"<<r.reusedRecords<<"}\n";
        }else throw std::runtime_error("invalid command");
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX edit: "<<e.what()<<'\n';return 1;}
}
