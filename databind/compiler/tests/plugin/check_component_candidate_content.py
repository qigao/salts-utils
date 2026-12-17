import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description="Check emitted ComponentProvider source.")
    parser.add_argument("header", type=Path)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()

    header = args.header.read_text(encoding="utf-8")
    source = args.source.read_text(encoding="utf-8")
    for token in (
        "CMETA_INTERFACE(",
        "CMETA_OBJECT_INTERFACE_ADAPTER(",
        "AddRequest_native_cmeta_type",
        "AddResponse_native_cmeta_type",
        "FR2",
        "CMETA_PARAM_IN | CMETA_PARAM_BORROWED",
        "CMETA_PARAM_OUT | CMETA_PARAM_BORROWED",
        "CMETA_ABI_OBJECT_POINTER",
        "CMETA_RESULT_VALUE",
        "unknown",
    ):
        if token not in header:
            raise SystemExit(f"Missing FR2 header contract: {token}")

    for token in (
        "CMETA_STATIC_ASSERT(",
        "CMETA_TYPE_MATCHES(",
        "CMETA_IMPLEMENTS(",
        "CMETA_COMPONENT_PROVIDES",
        "salts_configurator_provider_binding",
        "SALTS_CONFIGURATOR_PROVIDER_BINDING_ABI_VERSION",
        "salts_service_host_provider",
        "WasmRuntime.Calculator",
        "cmeta_object_borrow(",
        "SALTS_SERVICE_HOST_PROVIDER_CONTRACT_ID",
        "SALTS_SERVICE_HOST_PROVIDER_CONTRACT_VERSION",
        "CMETA_PLUGIN_DECLARE(",
    ):
        if token not in source:
            raise SystemExit(f"Missing ComponentProvider contract: {token}")

    for token in (
        "CMETA_PLUGIN_EXPORT_FUNCTION",
        "CMeta::ServiceHost",
        "CMeta::Configurator",
        "dlopen(",
        "LoadLibrary(",
        "fallback",
    ):
        if token in source:
            raise SystemExit(f"Generator introduced forbidden runtime/ABI path: {token}")


if __name__ == "__main__":
    main()
