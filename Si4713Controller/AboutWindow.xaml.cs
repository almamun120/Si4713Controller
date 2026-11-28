using System.Windows;

namespace Si4713Controller
{
    public partial class AboutWindow : Window
    {
        public AboutWindow()
        {
            InitializeComponent();
        }

        private void BtnCloseAbout_Click(object sender, RoutedEventArgs e)
        {
            this.Close();
        }
    }
}
