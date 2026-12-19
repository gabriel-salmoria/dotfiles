-- ~/.config/nvim/lua/plugins/nvim-tree.lua
return {
    "nvim-tree/nvim-tree.lua",
    dependencies = { "nvim-tree/nvim-web-devicons" },
    keys = {
        { "<M-h>", "<cmd>NvimTreeToggle<CR>", desc = "Toggle Explorer" },
    },
    config = function()
        require("nvim-tree").setup({
            view = {
                width = 30,
                side = "left",
            },
            renderer = {
                group_empty = true,
            },
        })
    end
}
