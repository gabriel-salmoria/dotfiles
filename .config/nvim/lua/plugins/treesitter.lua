-- ~/.config/nvim/lua/plugins/treesitter.lua
return {
    'nvim-treesitter/nvim-treesitter',
    branch = 'main',
    build = ':TSUpdate',
    config = function()
        local wanted = {
            "python", "cpp", "html", "javascript", "c", "lua", "vim"
        }

        if vim.fn.executable('tree-sitter') == 1 then
            local missing = vim.tbl_filter(function(lang)
                return not pcall(vim.treesitter.language.inspect, lang)
            end, wanted)
            if #missing > 0 then
                require('nvim-treesitter').install(missing)
            end
        end

        local disabled = { latex = true, rust = true }

        vim.api.nvim_create_autocmd('FileType', {
            pattern = '*',
            callback = function(args)
                local lang = vim.bo[args.buf].filetype
                if not disabled[lang] then
                    pcall(vim.treesitter.start, args.buf)
                end
            end,
        })
    end
}
