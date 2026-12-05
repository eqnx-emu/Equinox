# Fills each translation in the copied resources with the en-US strings it
# lacks: cmake -DI18N_DIR=<resources>/i18n -P FillTranslations.cmake
#
# Borealis looks a string up in the chosen language first. When the key is
# missing there, nlohmann::json throws before Borealis falls back to en-US,
# several times a frame on some screens. With every key present it never
# throws. The sources keep only real translations: this runs on the build's
# copy of the resources.

cmake_minimum_required(VERSION 3.19) # string(JSON)

function(json_quote text out)
    string(REPLACE "\\" "\\\\" text "${text}")
    string(REPLACE "\"" "\\\"" text "${text}")
    string(REPLACE "\n" "\\n" text "${text}")
    string(REPLACE "\r" "\\r" text "${text}")
    string(REPLACE "\t" "\\t" text "${text}")
    set(${out} "\"${text}\"" PARENT_SCOPE)
endfunction()

# Copies into `lang` every key of `en` that it does not have, at any depth.
function(fill_missing en lang out)
    string(JSON count LENGTH "${en}")
    if (count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach (i RANGE ${last})
            string(JSON key MEMBER "${en}" ${i})
            string(JSON type TYPE "${en}" "${key}")
            string(JSON value GET "${en}" "${key}")
            string(JSON have ERROR_VARIABLE missing GET "${lang}" "${key}")
            if (type STREQUAL "OBJECT")
                if (missing)
                    set(have "{}")
                endif ()
                fill_missing("${value}" "${have}" value)
                string(JSON lang SET "${lang}" "${key}" "${value}")
            elseif (missing)
                if (type STREQUAL "STRING")
                    json_quote("${value}" value)
                elseif (type STREQUAL "BOOLEAN" AND value)
                    set(value true)
                elseif (type STREQUAL "BOOLEAN")
                    set(value false)
                elseif (type STREQUAL "NULL")
                    set(value null)
                endif ()
                string(JSON lang SET "${lang}" "${key}" "${value}")
            endif ()
        endforeach ()
    endif ()
    set(${out} "${lang}" PARENT_SCOPE)
endfunction()

file(GLOB languages LIST_DIRECTORIES true "${I18N_DIR}/*")
file(GLOB sources RELATIVE "${I18N_DIR}/en-US" "${I18N_DIR}/en-US/*.json")
foreach (dir ${languages})
    if (NOT IS_DIRECTORY "${dir}" OR dir MATCHES "/en-US$")
        continue()
    endif ()
    foreach (name ${sources})
        file(READ "${I18N_DIR}/en-US/${name}" en)
        set(lang "{}")
        if (EXISTS "${dir}/${name}")
            file(READ "${dir}/${name}" lang)
        endif ()
        fill_missing("${en}" "${lang}" lang)
        file(WRITE "${dir}/${name}" "${lang}")
    endforeach ()
endforeach ()
