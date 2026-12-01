# IRC §179 and §168(k) bonus depreciation, US federal (`section179_us_federal.so`).
# Links `depreciation_rule_port` and `fastjson` only -- never the engine; the whole point of the
# seam is that a tax-rule edit cannot cascade into `calculator_engine`.
# Auto-discovered by `src/depreciation_plugins/CMakeLists.txt`.
# @author Olumuyiwa Oluwasanmi
ofc_add_depreciation_plugin(section179_us_federal
    SOURCES section179_plugin.cpp
    LIBS fastjson
    MANIFEST manifest.json)
