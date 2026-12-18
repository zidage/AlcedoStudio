pub mod common {
    tonic::include_proto!("common");
}

pub mod semantic {
    tonic::include_proto!("semantic");
}

// The `altraw.ai` package is shared by ai_common.proto and segmentation.proto.
// A single tonic::include_proto!("altraw.ai") brings in every type from both
// files (tonic_prost_build emits one module per package). The dotted package
// name maps to nested modules `altraw::ai`, which we provide here so callers
// reach types as `crate::proto::altraw::ai::AiRequestHeader`.
pub mod altraw {
    pub mod ai {
        tonic::include_proto!("altraw.ai");
    }
}
