-- ~/.config/nvim/lua/plugins/lualine.lua
return {
    'nvim-lualine/lualine.nvim',
    dependencies = { 'nvim-tree/nvim-web-devicons', opt = true },
    -- Make sure it loads immediately so globalstatus applies on startup
    lazy = false, 
    config = function()
        -- Force Neovim to use a single global statusline at the very bottom
        vim.opt.laststatus = 3 

        local colors = {
            base        = '#191714',  
            surface     = '#211f1a',
            overlay     = '#211f1a',
            muted       = '#6e6a86',
            subtle      = '#908caa',
            text        = '#e0def4',
            love        = '#eb6f92',
            gold        = '#f6c177',
            pine        = '#9ccfd8',
            foam        = '#9ccfd8',
            iris        = '#c4a7e7'
        }

        local rose_pine = {
            normal = {
                a = {bg = colors.subtle, fg = colors.base, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.text},
                c = {bg = 'NONE', fg = colors.subtle}
            },
            insert = {
                a = {bg = colors.foam, fg = colors.base, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.text},
                c = {bg = 'NONE', fg = colors.text}
            },
            visual = {
                a = {bg = colors.iris, fg = colors.base, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.text},
                c = {bg = 'NONE', fg = colors.text}
            },
            replace = {
                a = {bg = colors.pine, fg = colors.base, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.text},
                c = {bg = 'NONE', fg = colors.text}
            },
            command = {
                a = {bg = colors.love, fg = colors.base, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.text},
                c = {bg = 'NONE', fg = colors.text}
            },
            inactive = {
                a = {bg = 'NONE', fg = colors.subtle, gui = 'bold'},
                b = {bg = 'NONE', fg = colors.subtle},
                c = {bg = 'NONE', fg = colors.subtle}
            }
        }

        require('lualine').setup{
            options = {
                icons_enabled = true,
                theme = rose_pine,
                section_separators = { left = '', right = '' },
                component_separators = { left = '', right = '' },
                disabled_filetypes = {
                    -- Added lowercase variants to ensure it catches all internal buffers
                    statusline = { "avante", "avante_input", "Avante", "AvanteInput", "AvanteSelectedFiles" },
                    winbar = {},
                },
                ignore_focus = { "avante", "avante_input", "Avante", "AvanteInput", "AvanteSelectedFiles" },
                always_divide_middle = true,
                globalstatus = true,
                refresh = {
                    statusline = 1000,
                    tabline = 1000,
                    winbar = 1000,
                }
            },
            sections = {
                lualine_a = { { 'mode', separator = { right = '', left = '' }, right_padding = 2 } },
                lualine_b = {'branch', 'diff', 'diagnostics'},
                lualine_c = {'filename'},
                lualine_x = {'encoding', 'fileformat', 'filetype'},
                lualine_y = {''},
                lualine_z = { { 'progress', separator = { right = '', left = '' } } },
            },
            inactive_sections = {
                lualine_a = {},
                lualine_b = {},
                lualine_c = {'filename'},
                lualine_y = {},
                lualine_z = { { 'progress', separator = { right = '', left = '' } } },
            },
            tabline = {},
            winbar = {},
            inactive_winbar = {},
            extensions = {}
        }
    end
}
