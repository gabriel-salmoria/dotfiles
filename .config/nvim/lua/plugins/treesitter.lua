-- ~/.config/nvim/lua/plugins/treesitter.lua
return {
    'nvim-treesitter/nvim-treesitter',
    branch = 'main',
    build = ':TSUpdate',
    config = function()
        require('nvim-treesitter').install({
            "python", "cpp", "html", "javascript", "c", "lua", "vim"
        })

        local disabled = { latex = true, rust = true }

        vim.api.nvim_create_autocmd('FileType', {
            pattern = '*',
            callback = function(args)
                local lang = vim.bo[args.buf].filetype
                if not disabled[lang] then
                    pcall(vim.treesitter.start)
                end
            end,
        })
    end
}
